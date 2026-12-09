/** @file standard_stream_backend_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Standard-channel ownership, buffered file positions and pipe transfers.
 */
#ifdef NDEBUG
#    undef NDEBUG
#endif
#include "lib/files/standard_stream_backend.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#    include <fcntl.h>
#    include <io.h>
#    define duplicate_to _dup2
#    define close_fd _close
#    define write_fd _write
#    define read_fd _read
#else
#    include <unistd.h>
#    define duplicate_to dup2
#    define close_fd close
#    define write_fd write
#    define read_fd read
#endif

static const unsigned char bytes[] = {0, 13, 10, 26, 255};

static void make_pipe(int ends[2]) {
#ifdef _WIN32
    assert(_pipe(ends, 4096, _O_BINARY) == 0);
#else
    assert(pipe(ends) == 0);
#endif
}

static void file_input(void) {
    FILE *fixture = fopen("standard-input.bin", "wb");
    assert(fixture && fwrite(bytes, 1, sizeof(bytes), fixture) == sizeof(bytes));
    assert(!fclose(fixture) && freopen("standard-input.bin", "rb", stdin));
    standard_stream_backend_t *input = open_standard_stream_backend(STANDARD_INPUT, NULL);
    assert(input && standard_stream_can_seek(input));
    unsigned char result[sizeof(bytes)];
    size_t used;
    int64_t position;
    assert(!write_standard_stream(input, bytes, 1, &used, NULL));
    assert(read_standard_stream(input, result, 1, &used, NULL) && used == 1 && !result[0]);
    assert(position_standard_stream(input, FILE_FROM_CURRENT, 0, &position, NULL) && position == 1);
    assert(!position_standard_stream(input, FILE_FROM_CURRENT, INT64_MIN, &position, NULL));
    assert(read_standard_stream(input, result, 1, &used, NULL) && used == 1 && result[0] == 13);
    assert(position_standard_stream(input, FILE_FROM_CURRENT, -1, &position, NULL)
           && position == 1);
    assert(read_standard_stream(input, result, 4, &used, NULL) && used == 4
           && !memcmp(result, bytes + 1, 4));
    assert(close_standard_stream(&input, NULL) && !input && close_standard_stream(&input, NULL));
    assert(!fseek(stdin, 0, SEEK_SET) && fgetc(stdin) == 0);
}

static void pipe_input(void) {
    int ends[2];
    make_pipe(ends);
    assert(duplicate_to(ends[0], 0) >= 0);
    close_fd(ends[0]);
    standard_stream_backend_t *input = open_standard_stream_backend(STANDARD_INPUT, NULL);
    assert(input && !standard_stream_can_seek(input));
    assert(write_fd(ends[1], bytes, sizeof(bytes)) == sizeof(bytes));
    unsigned char result[sizeof(bytes)];
    size_t used;
    assert(read_standard_stream(input, result, 1, &used, NULL) && used == 1);
    assert(read_standard_stream(input, result + 1, 4, &used, NULL) && used == 4);
    assert(!memcmp(result, bytes, sizeof(bytes)));
    close_fd(ends[1]);
    assert(read_standard_stream(input, result, 1, &used, NULL) && !used);
    assert(close_standard_stream(&input, NULL));
}

static void file_output(void) {
    assert(freopen("standard-output.bin", "w", stdout));
    standard_stream_backend_t *output = open_standard_stream_backend(STANDARD_OUTPUT, NULL);
    assert(output && standard_stream_can_seek(output));
    size_t used;
    assert(write_standard_stream(output, bytes, sizeof(bytes), &used, NULL)
           && used == sizeof(bytes));
    assert(close_standard_stream(&output, NULL));
    assert(fputc('!', stdout) == '!' && !fflush(stdout));
    FILE *fixture = fopen("standard-output.bin", "rb");
    unsigned char result[sizeof(bytes)];
    assert(fixture && fread(result, 1, sizeof(result), fixture) == sizeof(result));
    assert(!memcmp(result, bytes, sizeof(bytes)) && fgetc(fixture) == '!' && fgetc(fixture) == EOF);
    assert(!fclose(fixture));
}

static void pipe_output(standard_channel_t channel, int fd) {
    int ends[2];
    make_pipe(ends);
    assert(duplicate_to(ends[1], fd) >= 0);
    close_fd(ends[1]);
    standard_stream_backend_t *output = open_standard_stream_backend(channel, NULL);
    assert(output && !standard_stream_can_seek(output));
    unsigned char result[sizeof(bytes)];
    size_t used;
    assert(!read_standard_stream(output, result, 1, &used, NULL));
    assert(write_standard_stream(output, bytes, sizeof(bytes), &used, NULL)
           && used == sizeof(bytes));
    assert(flush_standard_stream(output, NULL));
    assert(read_fd(ends[0], result, sizeof(result)) == sizeof(result));
    assert(!memcmp(result, bytes, sizeof(bytes)));
    close_fd(ends[0]);
    assert(!write_standard_stream(output, bytes, 1, &used, NULL) && !used);
    assert(close_standard_stream(&output, NULL));
}

int main(void) {
    file_input();
    pipe_input();
    file_output();
    pipe_output(STANDARD_OUTPUT, 1);
    pipe_output(STANDARD_ERROR, 2);
    assert(!remove("standard-input.bin"));
    assert(!remove("standard-output.bin"));
    return 0;
}
