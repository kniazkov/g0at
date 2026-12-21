/** @file stream_contract_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Execute the public stream contracts against deterministic native fixtures.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "codegen/linker.h"
#include "lib/files/io.h"
#include "lib/files/standard_stream_backend.h"
#include "lib/memory/allocate.h"
#include "lib/resources/io_driver.h"
#include "model/byte_array.h"
#include "model/context.h"
#include "model/resource_release.h"
#include "model/standard_stream.h"
#include "model/stream.h"
#include "model/thread.h"
#include "unit/analysis_test_support.h"
#include "vm/gc_protocol.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

typedef struct {
    os_mutex_t *model_lock;
    os_mutex_t *gate;
    os_condition_t *changed;
    bool released;
    atomic_bool transfer_started;
    int status;
    unsigned closes, disposals, flushes;
    int flush_status;
    size_t read_offset, written, flushed;
    uint8_t output[32];
} native_t;

typedef struct {
    stream_object_t stream;
    const gchar_t *name;
    native_t native;
    native_t *unblocks;
    unsigned flushes, writes;
    int64_t position;
    gchar_t characters[3];
    size_t read_chars, written_chars;
} fixture_t;

static int native_close(void *payload) {
    native_t *native = payload;
    assert(!os_mutex_depth(native->model_lock));
    if (native->gate) {
        assert(lock_os_mutex(native->gate) == OS_THREAD_OK);
        while (!native->released)
            assert(wait_os_condition(native->changed, native->gate) == OS_THREAD_OK);
        assert(unlock_os_mutex(native->gate) == OS_THREAD_OK);
    }
    ++native->closes;
    return native->status;
}

static object_t *close_error(process_t *p, int status) {
    assert(status == -17);
    return create_string_object(p, STATIC_STRING(U"close failure"));
}

static int read_chunk(void *payload, uint8_t *out, size_t capacity, size_t *used) {
    native_t *native = payload;
    assert(capacity && !os_mutex_depth(native->model_lock));
    static const uint8_t input[] = {42, 0, 255, 17, 18, 19, 20};
    size_t remaining = sizeof(input) - native->read_offset;
    *used = remaining < capacity ? remaining : capacity;
    if (*used > 2)
        *used = 2;
    memcpy(out, input + native->read_offset, *used);
    native->read_offset += *used;
    return native->status && native->read_offset == 4 ? -1 : 0;
}

static int write_chunk(void *payload, const uint8_t *data, size_t length, size_t *used) {
    native_t *native = payload;
    assert(length && !os_mutex_depth(native->model_lock));
    if (native->gate && !native->written) {
        assert(lock_os_mutex(native->gate) == OS_THREAD_OK);
        atomic_store(&native->transfer_started, true);
        while (!native->released)
            assert(wait_os_condition(native->changed, native->gate) == OS_THREAD_OK);
        assert(unlock_os_mutex(native->gate) == OS_THREAD_OK);
    }
    if (native->status && native->written)
        return -1;
    *used = length > 2 ? 2 : length;
    assert(native->written + *used <= sizeof(native->output));
    memcpy(native->output + native->written, data, *used);
    native->written += *used;
    return 0;
}

static object_t *io_error(process_t *process, int status) {
    assert(status == -1);
    return create_string_object(process, STATIC_STRING(U"backend failure"));
}

static const byte_stream_backend_t bytes = {read_chunk, write_chunk, io_error};

static int flush_chunk(void *payload) {
    native_t *native = payload;
    assert(!os_mutex_depth(native->model_lock) && !native->closes);
    if (native->gate)
        assert(native->written == 4);
    ++native->flushes;
    if (!native->flush_status)
        native->flushed = native->written;
    return native->flush_status;
}

static const byte_stream_backend_t buffered_bytes = {.write = write_chunk,
                                                     .error = io_error,
                                                     .flush = flush_chunk};

/* The producer makes the second chunk available only after Goat sees the first line. */
static int read_line_chunk(void *payload, uint8_t *out, size_t capacity, size_t *used) {
    native_t *native = payload;
    static const char first[] = "one\r";
    static const char input[] = "one\r\n\xf0\x9f\x98\x80\xc3\xa9";
    assert(capacity && !os_mutex_depth(native->model_lock));
    size_t end = native->released ? sizeof(input) - 1 : sizeof(first) - 1;
    assert(native->released || native->read_offset < end);
    size_t remaining = end - native->read_offset;
    *used = remaining ? 1 : 0;
    memcpy(out, input + native->read_offset, *used);
    native->read_offset += *used;
    return 0;
}

static int release_line_chunk(void *payload) {
    ((native_t *)payload)->released = true;
    return 0;
}

static const byte_stream_backend_t line_bytes = {.read = read_line_chunk,
                                                 .write = write_chunk,
                                                 .flush = release_line_chunk};

static void dispose(void *payload) {
    ++((native_t *)payload)->disposals;
}

static operation_result_t perform(object_t *receiver,
                                  stream_operation_t op,
                                  object_t **args,
                                  uint16_t count,
                                  thread_t *thread) {
    fixture_t *fixture = (fixture_t *)receiver;
    if (fixture->native.status)
        return operation_exception(
            create_string_object(thread->process, STATIC_STRING(U"backend failure")));
    switch (op) {
        case STREAM_READ:
            assert(fixture->stream.kind == STREAM_KIND_TEXT);
            return operation_success(create_string_object(thread->process, STATIC_STRING(U"a")));
        case STREAM_WRITE_CHAR:
            assert(count == 1 && is_character_object(args[0]));
            assert(fixture->written_chars < sizeof(fixture->characters) / sizeof(gchar_t));
            fixture->characters[fixture->written_chars++] = get_object_integer_value(args[0]).value;
            break;
        case STREAM_READ_CHAR:
            assert(!count);
            if (fixture->read_chars == fixture->written_chars)
                return operation_success(get_null_object());
            return operation_success(
                create_character_object(thread->process,
                                        fixture->characters[fixture->read_chars++]));
        case STREAM_READ_LINE:
            return operation_success(create_string_object(thread->process, STATIC_STRING(U"line")));
        case STREAM_SEEK:
            fixture->position = get_object_integer_value(args[0]).value;
            break;
        case STREAM_TELL:
            if (fixture->native.gate)
                return operation_success(
                    create_integer_object(thread->process,
                                          atomic_load(&fixture->native.transfer_started)));
            return operation_success(create_integer_object(thread->process, fixture->position));
        case STREAM_WRITE:
        case STREAM_WRITE_LINE:
            ++fixture->writes;
            break;
        case STREAM_FLUSH:
            ++fixture->flushes;
            if (fixture->unblocks) {
                native_t *waiting = fixture->unblocks;
                assert(lock_os_mutex(waiting->gate) == OS_THREAD_OK);
                waiting->released = true;
                assert(broadcast_os_condition(waiting->changed) == OS_THREAD_OK);
                assert(unlock_os_mutex(waiting->gate) == OS_THREAD_OK);
            }
            break;
    }
    return operation_success(get_null_object());
}

static void generate_functions(node_t *node, code_builder_t *builder, data_builder_t *data) {
    if (node->vtbl->type == NODE_FUNCTION_OBJECT)
        generate_deferred_bytecode_from_node(node, builder, data);
    for (size_t i = 0; i < get_node_child_count(node); ++i)
        generate_functions(get_node_child(node, i), builder, data);
}

static native_t *input_gate;

/* Hold a real standard input read inside its resource lease until Goat releases it. */
bool paused_standard_read(standard_stream_backend_t *stream,
                          void *data,
                          size_t size,
                          size_t *used,
                          fs_error_t *error) {
    assert(!os_mutex_depth(input_gate->model_lock));
    assert(lock_os_mutex(input_gate->gate) == OS_THREAD_OK);
    atomic_store(&input_gate->transfer_started, true);
    while (!input_gate->released)
        assert(wait_os_condition(input_gate->changed, input_gate->gate) == OS_THREAD_OK);
    assert(unlock_os_mutex(input_gate->gate) == OS_THREAD_OK);
    return read_standard_stream(stream, data, size, used, error);
}

static void check_process_channels(void) {
    process_t *first = create_process();
    process_t *second = create_process();
    stream_object_t *a = (stream_object_t *)get_standard_stream(first, STANDARD_OUTPUT);
    stream_object_t *b = (stream_object_t *)get_standard_stream(second, STANDARD_OUTPUT);
    assert(a != b && a->control != b->control);
    assert(get_standard_stream(first, STANDARD_OUTPUT) == &a->base);
    resource_cleanup_batch_t batch = {0};
    assert(request_resource_close(a->control, &batch));
    drain_resource_cleanup_batch(&batch);
    assert(!stream_is_open(a) && stream_is_open(b));
    destroy_process(first);
    assert(stream_is_open(b));
    destroy_process(second);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    size_t before = get_allocated_memory_size();
    assert(freopen(argv[1], "rb", stdin) && !fseek(stdin, 0, SEEK_END));
    check_process_channels();
    process_t *p = create_process();
    fixture_t fixtures[] = {
        {.name = U"reader", .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_READABLE}},
        {.name = U"writer",
         .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_WRITABLE | STREAM_SEEKABLE}},
        {.name = U"text",
         .stream = {.kind = STREAM_KIND_TEXT, .capabilities = STREAM_READABLE | STREAM_WRITABLE}},
        {.name = U"faulty",
         .native.status = -17,
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_READABLE | STREAM_WRITABLE | STREAM_SEEKABLE}},
        {.name = U"waiting", .stream.kind = STREAM_KIND_BASE},
        {.name = U"paused",
         .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_WRITABLE | STREAM_SEEKABLE}},
        {.name = U"textInput",
         .stream = {.kind = STREAM_KIND_TEXT, .capabilities = STREAM_READABLE}},
        {.name = U"textOutput",
         .stream = {.kind = STREAM_KIND_TEXT, .capabilities = STREAM_WRITABLE}},
        {.name = U"shortWriter",
         .native.status = -17,
         .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_WRITABLE}},
        {.name = U"badText",
         .native.status = -17,
         .stream = {.kind = STREAM_KIND_TEXT, .capabilities = STREAM_READABLE | STREAM_WRITABLE}},
        {.name = U"lineSource",
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_READABLE | STREAM_WRITABLE,
                    .bytes = &line_bytes}},
        {.name = U"flushAndCloseFail",
         .native = {.status = -17, .flush_status = -1},
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_WRITABLE,
                    .bytes = &buffered_bytes}},
        {.name = U"onlyCloseFails",
         .native.status = -17,
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_WRITABLE,
                    .bytes = &buffered_bytes}},
        {.name = U"busySource",
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_WRITABLE | STREAM_SEEKABLE,
                    .bytes = &buffered_bytes}},
        {.name = U"writeSignal",
         .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_WRITABLE}},
        {.name = U"onReturn",
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_WRITABLE,
                    .bytes = &buffered_bytes}},
        {.name = U"onUnwind",
         .native = {.status = -17, .flush_status = -1},
         .stream = {.kind = STREAM_KIND_BYTE,
                    .capabilities = STREAM_WRITABLE,
                    .bytes = &buffered_bytes}},
        {.name = U"readSignal",
         .stream = {.kind = STREAM_KIND_BYTE, .capabilities = STREAM_SEEKABLE | STREAM_WRITABLE}}};
    input_gate = &fixtures[17].native;
    fixtures[17].unblocks = input_gate;
    assert(create_os_mutex(&input_gate->gate) == OS_THREAD_OK);
    assert(create_os_condition(&input_gate->changed) == OS_THREAD_OK);
    native_t *busy = &fixtures[13].native;
    fixtures[14].unblocks = busy;
    assert(create_os_mutex(&busy->gate) == OS_THREAD_OK);
    assert(create_os_condition(&busy->changed) == OS_THREAD_OK);
    native_t *waiting = &fixtures[4].native;
    native_t *paused = &fixtures[5].native;
    fixtures[5].unblocks = paused;
    assert(create_os_mutex(&paused->gate) == OS_THREAD_OK);
    assert(create_os_condition(&paused->changed) == OS_THREAD_OK);
    fixtures[1].unblocks = waiting;
    assert(create_os_mutex(&waiting->gate) == OS_THREAD_OK);
    assert(create_os_condition(&waiting->changed) == OS_THREAD_OK);
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(*fixtures); ++i) {
        fixture_t *fixture = &fixtures[i];
        fixture->stream.base = (object_t){.vtbl = get_byte_stream_proto()->vtbl, .process = p};
        fixture->stream.perform = perform;
        if (fixture->stream.kind == STREAM_KIND_BYTE && !fixture->stream.bytes)
            fixture->stream.bytes = &bytes;
        fixture->stream.close_error = close_error;
        fixture->native.model_lock = p->execution_mutex;
        fixture->stream.control = create_resource_control(&fixture->native, native_close, dispose);
        assert(fixture->stream.control);
        object_t *key =
            create_string_object(p, (string_value_t){fixture->name, STRLEN(fixture->name), false});
        assert(
            create_object_property(p->main_thread->context->data, key, &fixture->stream.base, true)
            == MSTAT_OK);
        DECREF(key);
    }

    string_value_t source = read_utf8_file(argv[1]);
    assert(source.data);
    arena_t *arena = create_arena(16);
    parser_memory_t memory = {arena, arena, arena, arena};
    node_t *node = parse_analysis_test_program(&memory, source);
    assert(node);
    code_builder_t *builder = create_code_builder();
    data_builder_t *data = create_data_builder();
    generate_bytecode_from_node(node, builder, data);
    generate_functions(node, builder, data);
    bytecode_t *code = link_code_and_data(builder, data);
    process_execution_enter(p);
    assert(configure_gc_boundaries(p, true, true));
    assert(configure_resource_cleanup(p, true, true));
    process_execution_leave(p);
    assert(run(p, code) == 0);
    free_bytecode(code);
    destroy_code_builder(builder);
    destroy_data_builder(data);
    destroy_arena(arena);
    FREE_STRING(source);
    assert(!fixtures[0].flushes && !fixtures[0].writes);
    const uint8_t expected[] = {0xaa, 1, 2, 3, 4, 5, 255};
    assert(fixtures[1].native.written == sizeof(expected));
    assert(!memcmp(expected, fixtures[1].native.output, sizeof(expected)));
    assert(fixtures[1].flushes == 1 && fixtures[3].native.written == 2);
    assert(fixtures[2].writes == 3 && fixtures[2].flushes == 1);
    assert(paused->written == 4 && !memcmp(paused->output, (uint8_t[]){1, 2, 3, 4}, 4));
    assert(fixtures[8].native.written == 2 && !memcmp(fixtures[8].native.output, "ab", 2));
    static const char encoded[] = "\xf0\x9f\x98\x80\xc3\xa9\r\n";
    const native_t *line = &fixtures[10].native;
    assert(line->written == sizeof(encoded) - 1 && !memcmp(line->output, encoded, line->written));
    assert(fixtures[11].native.flushes == 2 && fixtures[11].native.closes == 1);
    assert(fixtures[12].native.flushes == 2 && fixtures[12].native.closes == 1);
    assert(busy->flushes == 1 && busy->closes == 1);
    native_t *returned = &fixtures[15].native;
    assert(returned->flushes == 1 && returned->closes == 1 && returned->flushed == 2);
    assert(!memcmp(returned->output, "\xc3\xa9", 2));
    native_t *unwound = &fixtures[16].native;
    assert(unwound->flushes == 1 && unwound->closes == 1 && unwound->written == 2);
    assert(!unwound->flushed);
    destroy_process(p);
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(*fixtures); ++i) {
        assert(fixtures[i].native.closes == 1);
        io_supervisor_t *supervisor = fixtures[i].stream.io_supervisor;
        if (supervisor) {
            /* Stack-owned fixture, unlike the real stream vtable, must
               explicitly settle native users before freeing its backing data. */
            close_io_supervisor(supervisor);
            wait_io_supervisor_idle(supervisor);
            release_io_supervisor(supervisor);
        }
        release_resource_control(fixtures[i].stream.control, NULL);
        assert(fixtures[i].native.disposals == 1);
    }
    assert(destroy_os_condition(input_gate->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(input_gate->gate) == OS_THREAD_OK);
    assert(destroy_os_condition(busy->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(busy->gate) == OS_THREAD_OK);
    assert(destroy_os_condition(paused->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(paused->gate) == OS_THREAD_OK);
    assert(destroy_os_condition(waiting->changed) == OS_THREAD_OK);
    assert(destroy_os_mutex(waiting->gate) == OS_THREAD_OK);
    assert(before == get_allocated_memory_size());
    return 0;
}
