/** @file console_io_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Drive the standard stream buffer through scripted UTF-16 system transfers.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "builtins/registry.h"
#include "lib/files/console_io.h"
#include "lib/files/standard_stream_backend.h"
#include "lib/memory/allocate.h"
#include "model/process.h"

#include <assert.h>
#include <string.h>

static const uint16_t input[] = {0x416, 13, 0xd83d, 0xde00, 0, 10, 0xdc00, 0xd800};
static const uint8_t expected[] = {0xd0, 0x96, 13, 0xf0, 0x9f, 0x98, 0x80, 0, 10};
static size_t consumed, reads, flushes, writes, produced;
static uint16_t output[4100];
static bool fail_flush, stalled;
static size_t fail_at;

static bool
read_units(file_backend_t *file, uint16_t *data, size_t capacity, size_t *used, fs_error_t *error) {
    static const size_t chunks[] = {3, 4, 1, 0};
    assert(reads < sizeof(chunks) / sizeof(*chunks));
    *used = chunks[reads++];
    assert(*used <= capacity);
    memcpy(data, input + consumed, *used * sizeof(*data));
    consumed += *used;
    return true;
}

static bool flush_output(standard_channel_t channel, fs_error_t *error) {
    assert(channel == STANDARD_OUTPUT);
    ++flushes;
    return !fail_flush && flushes != fail_at;
}

static bool write_units(file_backend_t *file,
                        const uint16_t *data,
                        size_t length,
                        size_t *used,
                        fs_error_t *error) {
    assert(flushes && !fail_flush && length && length <= 4096);
    assert(data[length - 1] < 0xd800 || data[length - 1] > 0xdbff);
    ++writes;
    *used = stalled ? 0 : length;
    if (*used == 6)
        *used = 2;
    assert(produced + *used <= sizeof(output) / sizeof(*output));
    memcpy(output + produced, data, *used * sizeof(*data));
    produced += *used;
    return true;
}

const console_io_t *simulated_console(file_backend_t *file) {
    static const console_io_t io = {read_units, flush_output, write_units};
    return &io;
}

static void check_input(void) {
    standard_stream_backend_t *stream = open_standard_stream_backend(STANDARD_INPUT, NULL);
    assert(stream && !standard_stream_can_seek(stream));
    uint8_t bytes[8192];
    size_t used;
    assert(read_standard_stream(stream, bytes, 0, &used, NULL) && !reads);
    assert(read_standard_stream(stream, bytes, 1, &used, NULL) && used == 1);
    assert(read_standard_stream(stream, bytes + 1, 2, &used, NULL) && used == 2 && reads == 1);
    assert(read_standard_stream(stream, bytes + 3, 2, &used, NULL) && used == 2);
    assert(read_standard_stream(stream, bytes + 5, sizeof(bytes) - 5, &used, NULL) && used == 4);
    assert(!memcmp(bytes, expected, sizeof(expected)) && reads == 2);
    fs_error_t error = {0};
    assert(!read_standard_stream(stream, bytes, sizeof(bytes), &used, &error));
    assert(error.status == FS_INVALID && !used && reads == 2);
    clear_fs_error(&error);
    assert(!read_standard_stream(stream, bytes, sizeof(bytes), &used, &error));
    assert(error.status == FS_INVALID && !used && reads == 4);
    clear_fs_error(&error);
    assert(close_standard_stream(&stream, NULL));
}

static void check_output(void) {
    standard_stream_backend_t *stream = open_standard_stream_backend(STANDARD_OUTPUT, NULL);
    assert(stream && !standard_stream_can_seek(stream));
    size_t used;
    fail_flush = true;
    assert(!write_standard_text(stream, expected, sizeof(expected), &used, NULL));
    assert(flushes == 1 && !writes && !used);
    fail_flush = false;
    assert(write_standard_text(stream, expected, sizeof(expected), &used, NULL));
    assert(flushes == 2 && writes == 2 && used == sizeof(expected));
    assert(produced == 6 && !memcmp(input, output, produced * sizeof(*input)));
    produced = 0;
    uint8_t large[4095 + 4];
    memset(large, 'a', 4095);
    memcpy(large + 4095, expected + 3, 4);
    assert(write_standard_text(stream, large, sizeof(large), &used, NULL));
    assert(used == sizeof(large) && produced == 4097 && output[4095] == 0xd83d
           && output[4096] == 0xde00);
    stalled = true;
    assert(!write_standard_text(stream, expected, sizeof(expected), &used, NULL) && !used);
    assert(close_standard_stream(&stream, NULL));
}

static void check_print(void) {
    process_t *p = create_process();
    process_execution_enter(p);
    thread_t *thread = p->main_thread;
    stalled = false;
    flushes = writes = produced = 0;
    object_t *value = create_integer_object(p, 42);
    operation_result_t result = builtin_print.execute(&value, 1, thread);
    assert(!result.is_exception && result.value == get_null_object());
    assert(flushes == 2 && produced == 2 && output[0] == '4' && output[1] == '2');

    /* Fail only the mandatory flush after the empty line has reached the console. */
    fail_at = flushes + 2;
    result = builtin_println.execute(NULL, 0, thread);
    assert(result.is_exception && flushes == fail_at);
    DECREF(result.value);
#ifdef _WIN32
    assert(produced == 4 && output[2] == 13 && output[3] == 10);
#else
    assert(produced == 3 && output[2] == 10);
#endif
    fail_at = flushes + 1;
    result = builtin_print.execute(&value, 1, thread);
    assert(result.is_exception && writes == 2);
    DECREF(result.value);
    stalled = true;
    result = builtin_println.execute(&value, 1, thread);
    assert(result.is_exception && writes == 3);
    DECREF(result.value);
    DECREF(value);
    process_execution_leave(p);
    destroy_process(p);
}

static void check_input_builtin(void) {
    process_t *p = create_process();
    process_execution_enter(p);
    consumed = reads = flushes = 0;
    fail_at = 1;
    operation_result_t result = builtin_input.execute(NULL, 0, p->main_thread);
    assert(result.is_exception && flushes == 1 && !reads);
    DECREF(result.value);
    result = builtin_input.execute(NULL, 0, p->main_thread);
    assert(!result.is_exception && flushes == 2 && reads == 1);
    string_value_t line = convert_object_to_string(result.value);
    assert(line.length == 1 && line.data[0] == 0x416);
    FREE_STRING(line);
    DECREF(result.value);
    result = builtin_input.execute(NULL, 0, p->main_thread);
    assert(!result.is_exception && flushes == 3 && reads == 2);
    line = convert_object_to_string(result.value);
    assert(line.length == 2 && line.data[0] == 0x1f600 && !line.data[1]);
    FREE_STRING(line);
    DECREF(result.value);
    process_execution_leave(p);
    destroy_process(p);
}

int main(void) {
    size_t baseline = get_allocated_memory_size();
    assert(freopen("console-input.bin", "w+b", stdin));
    check_input();
    check_output();
    check_print();
    check_input_builtin();
    assert(!fclose(stdin) && !remove("console-input.bin"));
    assert(get_allocated_memory_size() == baseline);
    return 0;
}
