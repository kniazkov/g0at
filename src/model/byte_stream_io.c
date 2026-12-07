/** @file byte_stream_io.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Synchronous byte transfers independent of the concrete resource.
 */
#include "byte_array.h"
#include "byte_array_stream.h"
#include "encoded_stream.h"
#include "module_files.h"
#include "stream.h"
#include "vm/gc_protocol.h"

#include <stdlib.h>
#include <string.h>

static bool nonnegative(object_t *value, uint64_t *out) {
    if (!is_integer_object(value))
        return false;
    int64_t n = get_object_integer_value(value).value;
    if (n < 0)
        return false;
    *out = (uint64_t)n;
    return true;
}

static bool snapshot(object_t **args, uint16_t count, byte_buffer_t *buffer) {
    uint64_t offset = 0, length = 0;
    if (count > 1 && (!nonnegative(args[1], &offset) || offset > SIZE_MAX))
        return false;
    if (count > 2 && (!nonnegative(args[2], &length) || length > SIZE_MAX))
        return false;
    size_t size = (size_t)length;
    return snapshot_byte_array_range(args[0], (size_t)offset, count == 3 ? &size : NULL, buffer);
}

/* Bound each native read even when the caller supplied a huge Integer. */
enum {
    chunk_size = 4096
};

static bool read_bytes(const byte_stream_backend_t *backend,
                       void *payload,
                       size_t capacity,
                       bool all,
                       byte_buffer_t *out,
                       int *status) {
    uint8_t chunk[chunk_size];
    if (!capacity)
        return true;
    do {
        size_t used = 0;
        *status = backend->read(payload, chunk, capacity, &used);
        if (*status || used > capacity)
            return false;
        if (!used)
            return true;
        if (used > byte_buffer_limit() - out->length
            || !byte_buffer_reserve(out, out->length + used))
            return false;
        memcpy(out->data + out->length, chunk, used);
        out->length += used;
    } while (all);
    return true;
}

static bool write_bytes(const byte_stream_backend_t *backend,
                        void *payload,
                        const byte_buffer_t *buffer,
                        int *status) {
    size_t offset = 0;
    while (offset < buffer->length) {
        size_t used = 0, remaining = buffer->length - offset;
        *status = backend->write(payload, buffer->data + offset, remaining, &used);
        if (*status || !used || used > remaining)
            return false;
        offset += used;
    }
    return true;
}

/* One lease covers the complete character, including short transfers. A concurrent
 * direct byte operation or close cannot split a scalar in two. */
static operation_result_t native_transfer(stream_object_t *stream,
                                          stream_operation_t op,
                                          bool writing,
                                          byte_buffer_t *buffer,
                                          uint64_t size,
                                          stream_encoding_t encoding,
                                          thread_t *thread) {
    const byte_stream_backend_t *backend = stream->bytes;
    resource_control_t *control = stream->control;
    os_mutex_t *view_gate = encoded_stream_gate(stream);
    process_t *p = thread->process;
    module_initializer_pause_t pause = {0};
    bool ok = false;
    int status = 0;
    stream_decode_result_t decoded = STREAM_DECODE_MORE;
    gchar_t scalar = 0;
    if (!os_mutex_depth(p->initialization_mutex) || pause_module_initializer(p, &pause)) {
        gc_participant_t *wait = gc_call_wait_begin(thread);
        size_t depth = process_execution_suspend(p);
        if (view_gate && lock_os_mutex(view_gate) != OS_THREAD_OK)
            abort();
        resource_operation_t lease = {0};
        if (begin_resource_operation(control, &lease)) {
            if (op == STREAM_FLUSH) {
                status = backend->flush(lease.payload);
                ok = !status;
            } else if (op == STREAM_READ_CHAR) {
                stream_decoder_t decoder = {.encoding = encoding};
                do {
                    uint8_t byte;
                    size_t got = 0, used;
                    status = backend->read(lease.payload, &byte, 1, &got);
                    if (status || got > 1)
                        break;
                    decoded = decode_stream_scalar(&decoder, &byte, got, !got, &used, &scalar);
                } while (decoded == STREAM_DECODE_MORE);
                ok = decoded == STREAM_DECODE_SCALAR || decoded == STREAM_DECODE_END;
            } else
                ok = writing ? write_bytes(backend, lease.payload, buffer, &status)
                             : read_bytes(backend,
                                          lease.payload,
                                          size < chunk_size ? (size_t)size : chunk_size,
                                          op == STREAM_READ_ALL,
                                          buffer,
                                          &status);
            end_resource_operation(&lease, NULL);
        }
        if (view_gate && unlock_os_mutex(view_gate) != OS_THREAD_OK)
            abort();
        process_execution_resume(p, depth);
        resume_module_initializer(&pause);
        gc_call_wait_end(wait);
    }
    operation_result_t result;
    if (decoded == STREAM_DECODE_INVALID)
        return operation_exception(get_exception_invalid_argument());
    if (!ok)
        result = operation_exception(status && backend->error ? backend->error(p, status)
                                                              : get_exception_invalid_operation());
    else if (writing) {
        INCREF(&stream->base);
        result = operation_success(&stream->base);
    } else if (op == STREAM_READ_CHAR) {
        result = operation_success(
            decoded == STREAM_DECODE_END ? get_null_object() : create_character_object(p, scalar));
    } else if (op == STREAM_READ_BYTE) {
        result = operation_success(buffer->length ? create_integer_object(p, buffer->data[0])
                                                  : get_null_object());
    } else
        result = create_byte_array_literal(thread, buffer->data, buffer->length);
    return result;
}

operation_result_t transfer_stream_character(stream_object_t *source,
                                             stream_encoding_t encoding,
                                             stream_operation_t op,
                                             object_t **args,
                                             thread_t *thread) {
    bool memory = is_byte_array_stream(source);
    if (op == STREAM_READ_CHAR && memory)
        return read_byte_array_character(source, encoding);
    byte_buffer_t buffer = {0};
    bool writing = op == STREAM_WRITE_CHAR;
    if (!memory && (!source->bytes || (writing ? !source->bytes->write : !source->bytes->read)))
        return operation_exception(get_exception_invalid_operation());
    if (writing) {
        gchar_t scalar = (gchar_t)get_object_integer_value(args[0]).value;
        buffer.data =
            (uint8_t *)encode_stream_text(encoding, (string_view_t){&scalar, 1}, &buffer.length);
        if (!buffer.data)
            return operation_exception(get_exception_invalid_argument());
        buffer.capacity = buffer.length;
    }
    operation_result_t result =
        memory ? transfer_byte_array_stream(source, STREAM_WRITE, &buffer, 0, thread)
               : native_transfer(source, op, writing, &buffer, 0, encoding, thread);
    byte_buffer_destroy(&buffer);
    return result;
}

operation_result_t perform_byte_stream_io(stream_object_t *stream,
                                          stream_operation_t op,
                                          object_t **args,
                                          uint16_t count,
                                          thread_t *thread) {
    bool writing = op == STREAM_WRITE || op == STREAM_WRITE_BYTE || op == STREAM_FLUSH;
    const byte_stream_backend_t *backend = stream->bytes;
    if (!(stream->capabilities & (writing ? STREAM_WRITABLE : STREAM_READABLE))
        || (!is_byte_array_stream(stream)
            && (!backend || (writing ? !backend->write : !backend->read))))
        return operation_exception(get_exception_invalid_operation());
    byte_buffer_t buffer = {0};
    uint64_t size = op == STREAM_READ_BYTE ? 1 : UINT64_MAX;
    switch (op) {
        case STREAM_READ:
            if (count != 1 || !nonnegative(args[0], &size))
                goto invalid;
            break;
        case STREAM_WRITE_BYTE: {
            uint64_t byte;
            if (count != 1 || !nonnegative(args[0], &byte) || byte > 255)
                goto invalid;
            byte_buffer_resize(&buffer, 1, (uint8_t)byte);
            break;
        }
        case STREAM_WRITE: {
            if (!count || count > 3 || !get_byte_array_storage(args[0]))
                goto invalid;
            exception_t failure = gc_observe_object(thread, args[0]);
            if (failure.value) {
                INCREF(failure.value);
                return (operation_result_t){failure.value, true, failure.trace};
            }
            if (!snapshot(args, count, &buffer))
                goto invalid;
            break;
        }
        default:
            if (count)
                goto invalid;
    }

    if (is_byte_array_stream(stream)) {
        operation_result_t result = transfer_byte_array_stream(stream, op, &buffer, size, thread);
        byte_buffer_destroy(&buffer);
        return result;
    }
    operation_result_t result =
        native_transfer(stream, op, writing, &buffer, size, STREAM_UTF8, thread);
    byte_buffer_destroy(&buffer);
    return result;
invalid:
    return operation_exception(get_exception_invalid_argument());
}
