/** @file encoded_stream.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Lifetime and character dispatch of a byte stream's encoding view.
 */
#include "encoded_stream.h"

#include "byte_array_stream.h"
#include "gc_refcount.h"
#include "lib/memory/allocate.h"
#include "lib/resources/io_driver.h"
#include "object_state.h"
#include "process.h"
#include "resource_release.h"
#include "thread.h"

#include <stdatomic.h>

struct encoded_native_state_t {
    _Atomic size_t owners;
    bool pending_lf;
    char line_ending[3];
};

typedef struct {
    stream_object_t stream;
    stream_encoding_t encoding;
    os_mutex_t *gate;
    bool pending_lf;
    encoded_native_state_t *native;
    char line_ending[3];
    stream_object_t *memory; /* Managed source. Files share their native control instead. */
    object_t *gc_next;
    gc_refcount_t refs;
    object_state_t state;
} encoded_stream_t;

static object_vtbl_t vtbl;

bool is_encoded_stream(const stream_object_t *stream) {
    return stream->base.vtbl == &vtbl;
}

os_mutex_t *encoded_stream_gate(const stream_object_t *stream) {
    return is_encoded_stream(stream) ? ((const encoded_stream_t *)stream)->gate : NULL;
}

bool encoded_memory_stream_open(const stream_object_t *stream) {
    stream_object_t *source = ((const encoded_stream_t *)stream)->memory;
    return source && byte_array_stream_open(source);
}

void close_encoded_memory_stream(stream_object_t *stream) {
    encoded_stream_t *text = (encoded_stream_t *)stream;
    if (text->memory) {
        stream_object_t *source = text->memory;
        text->memory = NULL;
        close_byte_array_stream(source);
        DECREF(&source->base);
    }
}

bool request_encoded_stream_close(stream_object_t *view, resource_cleanup_batch_t *batch) {
    resource_cleanup_close_t flush = NULL;
    if ((view->capabilities & STREAM_WRITABLE) && view->bytes)
        flush = view->bytes->flush;
    return request_resource_close_with_flush(view->control, batch, flush);
}

static void release(object_t *obj) {
    stream_object_t *stream = (stream_object_t *)obj;
    if (stream->control) {
        if (stream->io_supervisor) {
            close_io_supervisor_with_resource_owner(stream->io_supervisor, stream->control);
            release_io_supervisor(stream->io_supervisor);
        }
        release_encoded_native_state(((encoded_stream_t *)obj)->native);
        process_t *p = obj->process;
        resource_cleanup_batch_t *batch = p->destruction_batch;
        if (!batch)
            batch = model_resource_cleanup_batch(p);
        if (p->destroying || process_stop_requested(p)) {
            resource_cleanup_close_t flush =
                (stream->capabilities & STREAM_WRITABLE) && stream->bytes ? stream->bytes->flush
                                                                          : NULL;
            defer_active_resource_close(stream->control, batch, flush);
        } else
            request_encoded_stream_close(stream, batch);
        release_model_resource(p, &stream->control);
    }
    if (destroy_os_mutex(((encoded_stream_t *)obj)->gate) != OS_THREAD_OK)
        abort();
    remove_object_from_list(&obj->process->objects, obj);
    FREE(obj);
}

static void retain(object_t *obj) {
    retain_gc_ref(&((encoded_stream_t *)obj)->refs);
}

static void drop(object_t *obj) {
    encoded_stream_t *text = (encoded_stream_t *)obj;
    if (text->state != DYING && release_gc_ref(&text->refs)) {
        text->state = DYING;
        enqueue_last_ref_release(obj);
    }
}

static void finalize(object_t *obj) {
    close_encoded_memory_stream((stream_object_t *)obj);
    release(obj);
}

static void mark(object_t *obj, object_t **pending) {
    encoded_stream_t *text = (encoded_stream_t *)obj;
    if (text->state == UNMARKED) {
        text->state = MARKED;
        text->gc_next = *pending;
        *pending = obj;
    }
}

static object_t **gc_link(object_t *obj) {
    return &((encoded_stream_t *)obj)->gc_next;
}

static void visit(object_t *obj, gc_edge_visitor_t visitor, void *data) {
    stream_object_t *source = ((encoded_stream_t *)obj)->memory;
    if (source)
        visitor(&source->base, true, data);
}

static void reconcile(object_t *obj) {
    encoded_stream_t *text = (encoded_stream_t *)obj;
    if (text->state == UNMARKED && text->memory) {
        close_marked_byte_array_stream(text->memory);
        drop_swept_reference(obj->process, &text->memory->base);
        text->memory = NULL;
    }
}

static void drop_swept(object_t *obj) {
    encoded_stream_t *text = (encoded_stream_t *)obj;
    if (text->state == MARKED)
        drop_swept_gc_ref(&text->refs);
}

static bool sweep(object_t *obj) {
    encoded_stream_t *text = (encoded_stream_t *)obj;
    if (text->state == UNMARKED) {
        release(obj);
        return true;
    }
    text->state = UNMARKED;
    return false;
}

static size_t owned_bytes(const object_t *obj) {
    return sizeof(encoded_stream_t);
}

void initialize_encoded_stream_vtbl(const object_vtbl_t *prototype) {
    vtbl = *prototype;
    vtbl.inc_ref = retain;
    vtbl.dec_ref = drop;
    vtbl.finalize_last_ref = finalize;
    vtbl.release = release;
    vtbl.mark = mark;
    vtbl.gc_link = gc_link;
    vtbl.visit_gc_edges = visit;
    vtbl.reconcile_swept_edges = reconcile;
    vtbl.drop_swept_reference = drop_swept;
    vtbl.sweep = sweep;
    vtbl.gc_owned_payload = owned_bytes;
}

encoded_native_state_t *retain_encoded_native_state(stream_object_t *view) {
    encoded_native_state_t *state = ((encoded_stream_t *)view)->native;
    if (state)
        atomic_fetch_add(&state->owners, 1);
    return state;
}

void release_encoded_native_state(encoded_native_state_t *state) {
    if (state && atomic_fetch_sub(&state->owners, 1) == 1)
        FREE(state);
}

bool *encoded_native_pending_lf(encoded_native_state_t *state) {
    return &state->pending_lf;
}

static void set_ending(char *target, const byte_buffer_t *ending) {
    memcpy(target, ending->data, ending->length);
    target[ending->length] = 0;
}

void set_encoded_ending(stream_object_t *view, const byte_buffer_t *ending) {
    set_ending(((encoded_stream_t *)view)->line_ending, ending);
}

void set_native_encoded_ending(encoded_native_state_t *state, const byte_buffer_t *ending) {
    set_ending(state->line_ending, ending);
}

static bool append_ending(const char *ending, byte_buffer_t *bytes) {
    size_t length = strlen(ending);
    size_t offset = bytes->length;
    if (offset > byte_buffer_limit() - length || !byte_buffer_resize(bytes, offset + length, 0))
        return false;
    memcpy(bytes->data + offset, ending, length);
    return true;
}

bool append_encoded_ending(stream_object_t *view, byte_buffer_t *bytes) {
    return append_ending(((encoded_stream_t *)view)->line_ending, bytes);
}

bool append_native_encoded_ending(encoded_native_state_t *state, byte_buffer_t *bytes) {
    return append_ending(state->line_ending, bytes);
}

static bool matches(string_view_t name, const char *ascii) {
    if (name.length != strlen(ascii))
        return false;
    for (size_t i = 0; i < name.length; ++i) {
        gchar_t c = name.data[i];
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if (c != (unsigned char)ascii[i])
            return false;
    }
    return true;
}

static operation_result_t
perform(object_t *obj, stream_operation_t op, object_t **args, uint16_t count, thread_t *thread) {
    encoded_stream_t *text = (encoded_stream_t *)obj;
    switch (op) {
        case STREAM_READ:
        case STREAM_READ_ALL:
        case STREAM_READ_LINE:
        case STREAM_READ_CHAR:
        case STREAM_WRITE:
        case STREAM_WRITE_CHAR:
        case STREAM_WRITE_LINE:
        case STREAM_LINE_ENDING:
            break;
        case STREAM_FLUSH:
            if (text->memory)
                return operation_success(get_null_object());
            /* Native flush is dispatched directly when the backend provides it. */
            return operation_exception(get_exception_invalid_operation());
        default:
            return operation_exception(get_exception_invalid_operation());
    }
    if (!text->memory)
        return transfer_encoded_stream(&text->stream,
                                       &text->stream,
                                       text->encoding,
                                       &text->pending_lf,
                                       op,
                                       args,
                                       count,
                                       thread);
    /* Managed transfers never suspend the model lock. */
    if (lock_os_mutex(text->gate) != OS_THREAD_OK)
        abort();
    operation_result_t result = transfer_encoded_stream(&text->stream,
                                                        text->memory,
                                                        text->encoding,
                                                        &text->pending_lf,
                                                        op,
                                                        args,
                                                        count,
                                                        thread);
    if (unlock_os_mutex(text->gate) != OS_THREAD_OK)
        abort();
    return result;
}

bool is_managed_encoded_stream(const stream_object_t *stream) {
    return is_encoded_stream(stream) && !stream->control;
}

object_t *encoded_stream_transfer_source(const stream_object_t *stream) {
    stream_object_t *source = ((const encoded_stream_t *)stream)->memory;
    return source ? &source->base : NULL;
}

object_t *create_encoded_stream_transfer_shell(process_t *process, const stream_object_t *source) {
    const encoded_stream_t *original = (const encoded_stream_t *)source;
    encoded_stream_t *copy = CALLOC(sizeof(*copy));
    if (create_os_mutex(&copy->gate) != OS_THREAD_OK) {
        FREE(copy);
        return NULL;
    }
    /* A managed operation never suspends the parent's model lock. The codec
       state is stable here and no original gate/control gets retained. */
    copy->encoding = original->encoding;
    copy->pending_lf = original->pending_lf;
    memcpy(copy->line_ending, original->line_ending, sizeof(copy->line_ending));
    copy->refs = 1;
    copy->stream.base = (object_t){.process = process, .vtbl = &vtbl};
    copy->stream.kind = source->kind;
    copy->stream.capabilities = source->capabilities;
    copy->stream.perform = perform;
    add_object_to_list(&process->objects, &copy->stream.base);
    return &copy->stream.base;
}

void link_encoded_stream_transfer(object_t *shell, object_t *source) {
    if (source) {
        INCREF(source);
        ((encoded_stream_t *)shell)->memory = (stream_object_t *)source;
    }
}

operation_result_t
open_encoded_stream(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    if (receiver->vtbl->type != TYPE_STREAM)
        return operation_exception(get_exception_invalid_operation());
    stream_object_t *source = (stream_object_t *)receiver;
    if (source->kind != STREAM_KIND_BYTE || !stream_is_open(source))
        return operation_exception(get_exception_invalid_operation());
    if (count != 1 || args[0]->vtbl->type != TYPE_STRING)
        return operation_exception(get_exception_invalid_argument());
    string_value_t value = convert_object_to_string(args[0]);
    string_view_t name = VALUE_TO_VIEW(value);
    bool ascii = matches(name, "ascii");
    bool valid = ascii || matches(name, "utf8") || matches(name, "utf-8");
    FREE_STRING(value);
    if (!valid)
        return operation_exception(get_exception_invalid_argument());
    process_t *p = thread->process;
    if (source->control && !model_resource_cleanup_batch(p))
        return operation_exception(get_exception_invalid_operation());
    encoded_stream_t *text = CALLOC(sizeof(*text));
    if (create_os_mutex(&text->gate) != OS_THREAD_OK) {
        FREE(text);
        return operation_exception(get_exception_invalid_operation());
    }
    text->encoding = ascii ? STREAM_ASCII : STREAM_UTF8;
#ifdef _WIN32
    strcpy(text->line_ending, "\r\n");
#else
    strcpy(text->line_ending, "\n");
#endif
    text->refs = 1;
    text->stream.base = (object_t){.process = p, .vtbl = &vtbl};
    text->stream.kind = STREAM_KIND_TEXT;
    text->stream.capabilities = source->capabilities & (STREAM_READABLE | STREAM_WRITABLE);
    text->stream.perform = perform;
    if (source->control) {
        text->native = ALLOC(sizeof(*text->native));
        atomic_init(&text->native->owners, 1);
        text->native->pending_lf = false;
        memcpy(text->native->line_ending, text->line_ending, sizeof(text->line_ending));
        retain_resource_control(source->control);
        text->stream.control = source->control;
        text->stream.bytes = source->bytes;
        text->stream.close_error = source->close_error;
    } else {
        INCREF(receiver);
        text->memory = source;
    }
    add_object_to_list(&p->objects, &text->stream.base);
    return operation_success(&text->stream.base);
}
