/** @file byte_stream_io.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Owned byte and text transfers independent of the concrete resource.
 */
#include "byte_array.h"
#include "byte_array_stream.h"
#include "encoded_stream.h"
#include "lib/files/io.h"
#include "lib/memory/allocate.h"
#include "lib/resources/io_driver.h"
#include "module_files.h"
#include "standard_stream.h"
#include "stream.h"
#include "vm/gc_protocol.h"

#include <inttypes.h>
#include <stdio.h>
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
                        bool encoded,
                        void *payload,
                        const byte_buffer_t *buffer,
                        int *status) {
    stream_write_bytes_t write =
        encoded && backend->write_text ? backend->write_text : backend->write;
    size_t offset = 0;
    while (offset < buffer->length) {
        size_t used = 0, remaining = buffer->length - offset;
        *status = write(payload, buffer->data + offset, remaining, &used);
        if (*status || !used || used > remaining)
            return false;
        offset += used;
    }
    return true;
}

#ifdef _WIN32
static const char ending[] = "\r\n";
#else
static const char ending[] = "\n";
#endif

/** VM and native output share text encoding selection, short writes and one flush. */
static bool print_bytes(const byte_stream_backend_t *backend,
                        void *payload,
                        const byte_buffer_t *buffer,
                        int *status,
                        bool track_stdout) {
    if (!write_bytes(backend, true, payload, buffer, status))
        return false;
    if (track_stdout && buffer->length)
        set_stdout_line_start(buffer->data[buffer->length - 1] == '\n');
    *status = backend->flush(payload);
    return !*status;
}

static bool write_integer_line(native_output_t *output, int64_t value) {
    char text[20 + sizeof(ending)];
    int length = snprintf(text, sizeof(text), "%" PRId64 "%s", value, ending);
    if (length < 0 || (size_t)length >= sizeof(text))
        return false;
    resource_operation_t lease = {0};
    if (!output->control || !begin_resource_operation(output->control, &lease))
        return false;
    byte_buffer_t buffer = {.data = (uint8_t *)text, .length = (size_t)length};
    bool ok = print_bytes(output->backend, lease.payload, &buffer, &output->status, true);
    end_resource_operation(&lease, NULL);
    return ok;
}

void bind_native_output(process_t *process, native_output_t *output) {
    stream_object_t *stream = (stream_object_t *)get_standard_stream(process, STANDARD_OUTPUT);
    output->println_int = write_integer_line;
    if (stream) {
        output->control = stream->control;
        output->backend = stream->bytes;
    }
}

void publish_native_service_error(thread_t *thread, const native_invocation_t *call) {
    if (!call->output.failed) {
        publish_exit_error(thread, call->exit_request.error);
        return;
    }
    const native_output_t *output = &call->output;
    clear_exception(&thread->exception);
    thread->exception.value = output->status && output->backend->error
                                  ? output->backend->error(thread->process, output->status)
                                  : get_exception_invalid_operation();
}

typedef struct {
    stream_decoder_t decoder;
    uint64_t remaining;
    stream_operation_t op;
    bool *pending_lf;
    bool terminated, invalid;
    gchar_t scalar;
    string_builder_t text;
} text_read_t;

/* Each byte completes at most one scalar, even when a chunk starts in the
 * middle of a sequence. This bound leaves the next call's bytes in the source. */
static bool read_text(text_read_t *request, stream_read_bytes_t read, void *payload, int *status) {
    uint8_t chunk[chunk_size];
    bool line = request->op == STREAM_READ_LINE;
    bool skip_lf = line && *request->pending_lf;
    *request->pending_lf = false;
    while (request->remaining) {
        size_t capacity = request->remaining < chunk_size ? (size_t)request->remaining : chunk_size;
        /* Leave everything after a line terminator available to the next reader. */
        if (line)
            capacity = 1;
        size_t got = 0;
        *status = read(payload, chunk, capacity, &got);
        if (*status || got > capacity)
            return false;
        size_t offset = 0;
        do {
            size_t used;
            stream_decode_result_t decoded = decode_stream_scalar(&request->decoder,
                                                                  chunk + offset,
                                                                  got - offset,
                                                                  got == 0,
                                                                  &used,
                                                                  &request->scalar);
            offset += used;
            if (decoded == STREAM_DECODE_INVALID) {
                request->invalid = true;
                return false;
            }
            if (decoded == STREAM_DECODE_END)
                return true;
            if (decoded == STREAM_DECODE_SCALAR) {
                if (skip_lf) {
                    skip_lf = false;
                    if (request->scalar == '\n')
                        continue;
                }
                if (line && (request->scalar == '\r' || request->scalar == '\n')) {
                    *request->pending_lf = request->scalar == '\r';
                    request->terminated = true;
                    return true;
                }
                --request->remaining;
                if (request->op != STREAM_READ_CHAR)
                    append_char(&request->text, request->scalar);
            }
        } while (offset < got);
    }
    return true;
}

static operation_result_t text_result(process_t *p, text_read_t *request) {
    if (request->op == STREAM_READ_LINE && !request->terminated && !request->text.length)
        return operation_success(get_null_object());
    if (request->op == STREAM_READ_CHAR)
        return operation_success(request->remaining ? get_null_object()
                                                    : create_character_object(p, request->scalar));
    return operation_success(create_string_object(
        p,
        (string_value_t){request->text.data, request->text.length, request->text.data != NULL}));
}

static operation_result_t supervised_transfer(stream_object_t *stream,
                                              stream_operation_t op,
                                              bool writing,
                                              byte_buffer_t *buffer,
                                              uint64_t size,
                                              text_read_t *text,
                                              thread_t *thread,
                                              bool direct_input);

operation_result_t read_standard_input(thread_t *thread) {
    process_t *p = thread->process;
    stream_object_t *input = (stream_object_t *)get_standard_stream(p, STANDARD_INPUT);
    stream_object_t *output = (stream_object_t *)get_standard_stream(p, STANDARD_OUTPUT);
    if (!input || !output)
        return operation_exception(get_exception_invalid_operation());
    byte_buffer_t buffer = {0};
    if (stream_is_open(output)) {
        /* Wait for the output lease to end before submitting the input ticket. */
        operation_result_t flushed =
            supervised_transfer(output, STREAM_FLUSH, true, &buffer, 0, NULL, thread, true);
        if (flushed.is_exception
            && (flushed.value != get_exception_invalid_operation() || stream_is_open(output)))
            return flushed;
        DECREF(flushed.value);
    }
    text_read_t request = {.decoder.encoding = STREAM_UTF8,
                           .op = STREAM_READ_LINE,
                           .remaining = UINT64_MAX};
    return supervised_transfer(input, STREAM_READ_LINE, false, &buffer, 0, &request, thread, true);
}

static operation_result_t print_standard_channel(thread_t *thread,
                                                 standard_channel_t channel,
                                                 string_view_t value,
                                                 bool newline) {
    stream_object_t *stream = (stream_object_t *)get_standard_stream(thread->process, channel);
    if (!stream || !(stream->capabilities & STREAM_WRITABLE))
        return operation_exception(get_exception_invalid_operation());
    if (!(channel == STANDARD_ERROR && is_byte_array_stream(stream))
        && (!stream->bytes || (!stream->bytes->write && !stream->bytes->write_text)
            || !stream->bytes->flush))
        return operation_exception(get_exception_invalid_operation());
    byte_buffer_t buffer = {0};
    buffer.data = (uint8_t *)encode_utf8_view(value, &buffer.length);
    if (!buffer.data)
        return operation_exception(get_exception_invalid_argument());
    buffer.capacity = buffer.length;
    if (newline) {
        size_t size = sizeof(ending) - 1;
        if (buffer.length > byte_buffer_limit() - size
            || !byte_buffer_reserve(&buffer, buffer.length + size)) {
            byte_buffer_destroy(&buffer);
            return operation_exception(get_exception_invalid_argument());
        }
        memcpy(buffer.data + buffer.length, ending, size);
        buffer.length += size;
    }
    /* The host may install an already-owned managed stderr while the VM is cold.
       This is not a cross-process redirection: only the child graph is touched. */
    if (channel == STANDARD_ERROR && is_byte_array_stream(stream)) {
        operation_result_t result =
            transfer_byte_array_stream(stream, STREAM_WRITE, &buffer, 0, thread);
        byte_buffer_destroy(&buffer);
        return result;
    }
    /* The print builtin is also called by direct native module hosts. Keep
       its established output admission rather than requiring an I/O ticket. */
    process_t *p = thread->process;
    module_initializer_pause_t pause = {0};
    bool ok = false;
    int status = 0;
    if (!os_mutex_depth(p->initialization_mutex) || pause_module_initializer(p, &pause)) {
        gc_participant_t *wait = gc_call_wait_begin(thread);
        size_t depth = process_execution_suspend(p);
        resource_operation_t lease = {0};
        if (begin_resource_operation(stream->control, &lease)) {
            ok = print_bytes(stream->bytes,
                             lease.payload,
                             &buffer,
                             &status,
                             channel == STANDARD_OUTPUT);
            end_resource_operation(&lease, NULL);
        }
        process_execution_resume(p, depth);
        resume_module_initializer(&pause);
        gc_call_wait_end(wait);
    }
    byte_buffer_destroy(&buffer);
    if (ok)
        return operation_success(get_null_object());
    return operation_exception(status && stream->bytes && stream->bytes->error
                                   ? stream->bytes->error(p, status)
                                   : get_exception_invalid_operation());
}

operation_result_t print_standard_output(thread_t *thread, string_view_t value, bool newline) {
    return print_standard_channel(thread, STANDARD_OUTPUT, value, newline);
}

operation_result_t print_standard_error(thread_t *thread, string_view_t value, bool newline) {
    return print_standard_channel(thread, STANDARD_ERROR, value, newline);
}

static bool encode_output(stream_encoding_t encoding,
                          stream_operation_t op,
                          object_t **args,
                          uint16_t count,
                          byte_buffer_t *buffer) {
    gchar_t scalar;
    string_value_t value = EMPTY_STRING_VALUE;
    if (op == STREAM_WRITE_CHAR) {
        scalar = (gchar_t)get_object_integer_value(args[0]).value;
        value = (string_value_t){&scalar, 1, false};
    } else if (count) {
        value = convert_object_to_string(args[0]);
    }
    string_view_t input = VALUE_TO_VIEW(value);
    bool valid = op != STREAM_LINE_ENDING
                 || string_view_equals(input, VALUE_TO_VIEW(STATIC_STRING(U"\n")))
                 || string_view_equals(input, VALUE_TO_VIEW(STATIC_STRING(U"\r")))
                 || string_view_equals(input, VALUE_TO_VIEW(STATIC_STRING(U"\r\n")));
    if (valid)
        buffer->data = (uint8_t *)encode_stream_text(encoding, input, &buffer->length);
    FREE_STRING(value);
    buffer->capacity = buffer->length;
    return buffer->data != NULL;
}

operation_result_t transfer_encoded_stream(stream_object_t *view,
                                           stream_object_t *source,
                                           stream_encoding_t encoding,
                                           bool *pending_lf,
                                           stream_operation_t op,
                                           object_t **args,
                                           uint16_t count,
                                           thread_t *thread) {
    bool memory = is_byte_array_stream(source);
    byte_buffer_t buffer = {0};
    bool writing = op != STREAM_READ && op != STREAM_READ_ALL && op != STREAM_READ_CHAR
                   && op != STREAM_READ_LINE;
    if (!memory && op != STREAM_LINE_ENDING
        && (!source->bytes || (writing ? !source->bytes->write : !source->bytes->read)))
        return operation_exception(get_exception_invalid_operation());
    if (!writing) {
        text_read_t request = {.decoder.encoding = encoding, .op = op, .pending_lf = pending_lf};
        request.remaining = op == STREAM_READ_CHAR ? 1 : UINT64_MAX;
        if (op == STREAM_READ)
            request.remaining = (uint64_t)get_object_integer_value(args[0]).value;
        if (!memory)
            return supervised_transfer(source, op, false, &buffer, 0, &request, thread, false);
        int status;
        if (!read_text(&request, read_byte_array_chunk, source, &status)) {
            FREE(request.text.data);
            return operation_exception(get_exception_invalid_argument());
        }
        return text_result(thread->process, &request);
    }
    if (!encode_output(encoding, op, args, count, &buffer))
        return operation_exception(get_exception_invalid_argument());
    operation_result_t result;
    if (!memory)
        result = supervised_transfer(source, op, true, &buffer, 0, NULL, thread, false);
    else if (op == STREAM_LINE_ENDING) {
        set_encoded_ending(view, &buffer);
        result = operation_success(get_null_object());
    } else if (op == STREAM_WRITE_LINE && !append_encoded_ending(view, &buffer))
        result = operation_exception(get_exception_invalid_argument());
    else
        result = transfer_byte_array_stream(source, STREAM_WRITE, &buffer, 0, thread);
    byte_buffer_destroy(&buffer);
    return result;
}

typedef struct {
    const byte_stream_backend_t *backend;
    byte_buffer_t bytes;
    stream_operation_t op;
    encoded_native_state_t *encoding_view;
    text_read_t text;
    bool text_read;
    size_t read_size;
    bool all;
    bool ok;
    int status;
} native_stream_request_t;

static native_stream_request_t *load_stream_request(const void *payload) {
    native_stream_request_t *request;
    memcpy(&request, payload, sizeof(request));
    return request;
}

static void dispose_stream_request(void *payload) {
    native_stream_request_t *request = load_stream_request(payload);
    byte_buffer_destroy(&request->bytes);
    FREE(request->text.text.data);
    release_encoded_native_state(request->encoding_view);
    FREE(request);
}

static int execute_stream_request(void *payload, io_kind_t kind, void *data, size_t size) {
    if (size != sizeof(native_stream_request_t *))
        abort();
    native_stream_request_t *request = load_stream_request(data);
    if (kind == IO_READ) {
        bool *pending = standard_input_pending_lf(request->backend, payload);
        if (request->text_read) {
            /* Text requests belong to the encoding view's own FIFO. */
            if (pending && request->encoding_view)
                *pending = false;
            request->text.pending_lf = request->encoding_view
                                           ? encoded_native_pending_lf(request->encoding_view)
                                           : pending;
            request->ok =
                read_text(&request->text, request->backend->read, payload, &request->status);
        } else {
            if (pending)
                *pending = false;
            request->ok = read_bytes(request->backend,
                                     payload,
                                     request->read_size,
                                     request->all,
                                     &request->bytes,
                                     &request->status);
        }
    } else if (request->op == STREAM_LINE_ENDING) {
        set_native_encoded_ending(request->encoding_view, &request->bytes);
        request->ok = true;
    } else if (request->op == STREAM_WRITE_LINE) {
        request->ok =
            append_native_encoded_ending(request->encoding_view, &request->bytes)
            && write_bytes(request->backend, true, payload, &request->bytes, &request->status);
    } else if (kind == IO_WRITE)
        request->ok = write_bytes(request->backend,
                                  request->encoding_view != NULL,
                                  payload,
                                  &request->bytes,
                                  &request->status);
    else {
        request->status = request->backend->flush(payload);
        request->ok = !request->status;
    }
    return 0;
}

typedef struct {
    io_supervisor_t *supervisor;
    native_stream_request_t *request;
    io_kind_t kind;
} native_stream_submission_t;

static io_ticket_t *submit_stream_request(void *opaque) {
    native_stream_submission_t *submission = opaque;
    return submit_owned_supervised_io(submission->supervisor,
                                      submission->kind,
                                      &submission->request,
                                      sizeof(submission->request),
                                      dispose_stream_request);
}

static operation_result_t supervised_transfer(stream_object_t *stream,
                                              stream_operation_t op,
                                              bool writing,
                                              byte_buffer_t *buffer,
                                              uint64_t size,
                                              text_read_t *text,
                                              thread_t *thread,
                                              bool direct_input) {
    process_t *process = thread->process;
    if (!stream_is_open(stream))
        return operation_exception(get_exception_invalid_operation());
    if (!stream->io_supervisor)
        stream->io_supervisor = create_io_supervisor(stream->control, execute_stream_request, -1);
    module_initializer_pause_t pause = {0};
    if (!stream->io_supervisor
        || (os_mutex_depth(process->initialization_mutex)
            && !pause_module_initializer(process, &pause)))
        return operation_exception(get_exception_invalid_operation());

    /* Move the snapshot to the ticket. A stopped waiter never inspects late
       worker state and leaves all request bytes owned by the native driver. */
    native_stream_request_t *request = ALLOC(sizeof(*request));
    *request = (native_stream_request_t){.backend = stream->bytes,
                                         .bytes = *buffer,
                                         .read_size = size < chunk_size ? (size_t)size : chunk_size,
                                         .all = op == STREAM_READ_ALL};
    request->op = op;
    if (is_encoded_stream(stream))
        request->encoding_view = retain_encoded_native_state(stream);
    if (text) {
        request->text = *text;
        /* Never give the worker a pointer into the model or the caller stack. */
        request->text.pending_lf = NULL;
        request->text_read = true;
    }
    *buffer = (byte_buffer_t){0};
    native_stream_submission_t submission = {stream->io_supervisor,
                                             request,
                                             op == STREAM_FLUSH ? IO_FLUSH
                                             : writing          ? IO_WRITE
                                                                : IO_READ};
    io_ticket_t *ticket = NULL;
    int status = -1;
    bool completed = submit_process_io(thread,
                                       submit_stream_request,
                                       &submission,
                                       &ticket,
                                       &status,
                                       direct_input,
                                       &pause);
    resume_module_initializer(&pause);

    operation_result_t result = operation_exception(get_exception_invalid_operation());
    if (completed && !process_stop_requested(process)) {
        /* Same-VM submissions require the execution lock we hold here.
           A successful last request may retire only non-I/O housekeeping;
           never wait for an active/pending ticket or on the stop path. */
        settle_completed_io_supervisor(stream->io_supervisor);
    }
    if (completed && !status && !process_stop_requested(process)) {
        if (!request->ok && request->text.invalid)
            result = operation_exception(get_exception_invalid_argument());
        else if (!request->ok && request->status && request->backend->error)
            result = operation_exception(request->backend->error(process, request->status));
        else if (request->ok) {
            if (request->text_read) {
                result = text_result(process, &request->text);
                request->text.text.data = NULL;
            } else if (writing) {
                INCREF(&stream->base);
                result = operation_success(&stream->base);
            } else if (op == STREAM_READ_BYTE)
                result = operation_success(
                    request->bytes.length ? create_integer_object(process, request->bytes.data[0])
                                          : get_null_object());
            else
                result =
                    create_byte_array_literal(thread, request->bytes.data, request->bytes.length);
        }
    }
    if (ticket)
        release_io_ticket(ticket);
    else
        dispose_stream_request(&request);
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
        supervised_transfer(stream, op, writing, &buffer, size, NULL, thread, false);
    byte_buffer_destroy(&buffer);
    return result;
invalid:
    return operation_exception(get_exception_invalid_argument());
}
