/** @file standard_stream_backend.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Binary standard channels and the shared unread bytes of standard input.
 */
#define _POSIX_C_SOURCE 200809L
#include "standard_stream_backend.h"

#include "console_io.h"
#include "file_system_internal.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

#include <errno.h>
#include <string.h>
#ifndef _WIN32
#    include <pthread.h>
#    include <signal.h>
#    include <time.h>
#endif

enum {
    input_capacity = 4096
};

struct standard_stream_backend_t {
    file_backend_t *file;
    standard_channel_t channel;
    const console_io_t *console;
    uint16_t high_surrogate;
    bool invalid_input;
    size_t cursor, end;
    unsigned char input[];
};

standard_stream_backend_t *open_standard_stream_backend(standard_channel_t channel,
                                                        fs_error_t *error) {
    file_backend_t *file = duplicate_standard_file(channel, error);
    if (!file)
        return NULL;
    standard_stream_backend_t *stream =
        CALLOC(sizeof(*stream) + (channel == STANDARD_INPUT ? input_capacity : 0));
    stream->file = file;
    stream->console = get_console_io(file);
    stream->channel = channel;
    return stream;
}

bool standard_stream_can_seek(standard_stream_backend_t *stream) {
    return !stream->console && file_backend_can_seek(stream->file);
}

bool position_standard_stream(standard_stream_backend_t *stream,
                              file_origin_t origin,
                              int64_t offset,
                              int64_t *position,
                              fs_error_t *error) {
    int64_t unread = (int64_t)(stream->end - stream->cursor);
    if (origin == FILE_FROM_CURRENT) {
        if (!offset) {
            if (!position_file_backend(stream->file, origin, 0, position, error))
                return false;
            *position -= unread;
            return true;
        }
        if (offset < INT64_MIN + unread)
            return fs_fail(error, FS_INVALID, EINVAL, "seek", "stdin");
        offset -= unread;
    }
    if (!position_file_backend(stream->file, origin, offset, position, error))
        return false;
    stream->cursor = stream->end = 0;
    return true;
}

/* A leading saved surrogate and each new UTF-16 unit need at most three
 * UTF-8 bytes per unit. Return any complete prefix before asking for more. */
static bool fill_console_input(standard_stream_backend_t *stream, fs_error_t *error) {
    if (stream->invalid_input) {
        stream->invalid_input = false;
        return fs_fail(error, FS_INVALID, EILSEQ, "UTF-16", "stdin");
    }
    uint16_t units[input_capacity / 3];
    for (;;) {
        size_t prefix = stream->high_surrogate ? 1 : 0;
        units[0] = stream->high_surrogate;
        size_t count = 0;
        size_t capacity = sizeof(units) / sizeof(*units) - prefix;
        if (!stream->console->read(stream->file, units + prefix, capacity, &count, error))
            return false;
        if (count > capacity)
            return fs_fail(error, FS_IO, EIO, "ReadConsoleW", "stdin");
        stream->high_surrogate = 0;
        if (!count && !prefix)
            return true;
        size_t length = prefix + count;
        if (count && units[length - 1] >= 0xd800 && units[length - 1] <= 0xdbff)
            stream->high_surrogate = units[--length];
        if (!length)
            continue;
        if (!utf16_to_utf8_buffer(units, length, stream->input, input_capacity, &stream->end)) {
            if (!stream->end)
                return fs_fail(error, FS_INVALID, EILSEQ, "UTF-16", "stdin");
            /* A malformed unit beyond a completed line belongs to the next read. */
            stream->invalid_input = true;
        }
        return true;
    }
}

bool read_standard_stream(standard_stream_backend_t *stream,
                          void *data,
                          size_t size,
                          size_t *used,
                          fs_error_t *error) {
    *used = 0;
    if (stream->channel != STANDARD_INPUT)
        return fs_fail(error,
                       FS_ACCESS,
                       EACCES,
                       "read",
                       stream->channel == STANDARD_OUTPUT ? "stdout" : "stderr");
    if (!size)
        return true;
    if (stream->cursor == stream->end) {
        if (!stream->console && size >= input_capacity)
            return read_file_backend(stream->file, data, size, used, error);
        stream->cursor = stream->end = 0;
        bool ok = stream->console ? fill_console_input(stream, error)
                                  : read_file_backend(stream->file,
                                                      stream->input,
                                                      input_capacity,
                                                      &stream->end,
                                                      error);
        if (!ok)
            return false;
    }
    size_t available = stream->end - stream->cursor;
    *used = size < available ? size : available;
    memcpy(data, stream->input + stream->cursor, *used);
    stream->cursor += *used;
    return true;
}

bool write_standard_stream(standard_stream_backend_t *stream,
                           const void *data,
                           size_t size,
                           size_t *used,
                           fs_error_t *error) {
    *used = 0;
    if (stream->channel == STANDARD_INPUT)
        return fs_fail(error, FS_ACCESS, EACCES, "write", "stdin");
#ifdef _WIN32
    return write_file_backend(stream->file, data, size, used, error);
#else
    /* Report EPIPE to this writer without changing the host's SIGPIPE disposition. */
    sigset_t blocked, previous, pending;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    int status = pthread_sigmask(SIG_BLOCK, &blocked, &previous);
    if (status)
        return fs_fail(error, FS_IO, status, "signal mask", "");
    if (sigpending(&pending)) {
        int code = errno;
        pthread_sigmask(SIG_SETMASK, &previous, NULL);
        return fs_fail(error, FS_IO, code, "pending signals", "");
    }
    fs_error_t discarded = {0};
    fs_error_t *failure = error ? error : &discarded;
    bool ok = write_file_backend(stream->file, data, size, used, failure);
    if (!ok && failure->native_code == EPIPE && !sigismember(&pending, SIGPIPE)) {
        const struct timespec zero = {0};
        while (sigtimedwait(&blocked, NULL, &zero) < 0 && errno == EINTR) {
        }
    }
    pthread_sigmask(SIG_SETMASK, &previous, NULL);
    clear_fs_error(&discarded);
    return ok;
#endif
}

bool write_standard_text(standard_stream_backend_t *stream,
                         const uint8_t *data,
                         size_t size,
                         size_t *used,
                         fs_error_t *error) {
    if (!stream->console || stream->channel == STANDARD_INPUT)
        return write_standard_stream(stream, data, size, used, error);
    *used = 0;
    if (!size)
        return true;
    string_value_t text = decode_utf8_n((const char *)data, size);
    if (!text.data)
        return fs_fail(error, FS_INVALID, EILSEQ, "UTF-8", "console");
    size_t length;
    uint16_t *units = encode_utf16(VALUE_TO_VIEW(text), &length);
    FREE_STRING(text);
    bool ok = flush_standard_stream(stream, error);
    size_t offset = 0;
    while (ok && offset < length) {
        size_t chunk = length - offset;
        if (chunk > 4096) {
            chunk = 4096;
            if (units[offset + chunk - 1] >= 0xd800 && units[offset + chunk - 1] <= 0xdbff)
                --chunk;
        }
        size_t written = 0;
        ok = stream->console->write(stream->file, units + offset, chunk, &written, error);
        if (ok && (!written || written > chunk))
            ok = fs_fail(error, FS_IO, EIO, "WriteConsoleW", "console");
        offset += written;
    }
    FREE(units);
    if (ok)
        *used = size;
    return ok;
}

bool flush_standard_stream(standard_stream_backend_t *stream, fs_error_t *error) {
    if (stream->console && stream->channel != STANDARD_INPUT)
        return stream->console->flush(stream->channel, error);
    return flush_file_backend(stream->file, error);
}

bool close_standard_stream(standard_stream_backend_t **owner, fs_error_t *error) {
    standard_stream_backend_t *stream = *owner;
    if (!stream)
        return true;
    *owner = NULL;
    bool ok = close_file_backend(&stream->file, error);
    FREE(stream);
    return ok;
}
