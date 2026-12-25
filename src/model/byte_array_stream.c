/** @file byte_array_stream.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Managed stream with an independent cursor and a strong edge to its ByteArray.
 */
#include "byte_array_stream.h"

#include "byte_array.h"
#include "gc_refcount.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "object_state.h"
#include "process.h"

typedef struct {
    stream_object_t stream;
    object_t *array; /**< NULL after close. */
    int64_t position;
    gc_refcount_t refs;
    object_state_t state;
    object_t *gc_next;
} memory_stream_t;

static object_vtbl_t vtbl;

bool is_byte_array_stream(const stream_object_t *stream) {
    return stream->base.vtbl == &vtbl;
}

bool byte_array_stream_open(const stream_object_t *stream) {
    return ((const memory_stream_t *)stream)->array != NULL;
}

void close_byte_array_stream(stream_object_t *stream) {
    memory_stream_t *memory = (memory_stream_t *)stream;
    object_t *array = memory->array;
    memory->array = NULL;
    if (array)
        DECREF(array);
}

static void release(object_t *obj) {
    remove_object_from_list(&obj->process->objects, obj);
    FREE(obj);
}

static void inc_ref(object_t *obj) {
    retain_gc_ref(&((memory_stream_t *)obj)->refs);
}

static void dec_ref(object_t *obj) {
    memory_stream_t *memory = (memory_stream_t *)obj;
    if (memory->state != DYING && release_gc_ref(&memory->refs)) {
        memory->state = DYING;
        enqueue_last_ref_release(obj);
    }
}

static void finalize(object_t *obj) {
    close_byte_array_stream((stream_object_t *)obj);
    release(obj);
}

static size_t owned_bytes(const object_t *obj) {
    return sizeof(memory_stream_t);
}

static void mark(object_t *obj, object_t **pending) {
    memory_stream_t *memory = (memory_stream_t *)obj;
    if (memory->state == UNMARKED) {
        memory->state = MARKED;
        memory->gc_next = *pending;
        *pending = obj;
    }
}

static object_t **gc_link(object_t *obj) {
    return &((memory_stream_t *)obj)->gc_next;
}

static void visit_edges(object_t *obj, gc_edge_visitor_t visit, void *data) {
    object_t *array = ((memory_stream_t *)obj)->array;
    if (array)
        visit(array, true, data);
}

static void reconcile(object_t *obj) {
    if (((memory_stream_t *)obj)->state == UNMARKED)
        visit_edges(obj, drop_owned_swept_edge, obj->process);
}

static void drop_reference(object_t *obj) {
    memory_stream_t *memory = (memory_stream_t *)obj;
    if (memory->state == MARKED)
        drop_swept_gc_ref(&memory->refs);
}

static bool sweep(object_t *obj) {
    memory_stream_t *memory = (memory_stream_t *)obj;
    if (memory->state == UNMARKED) {
        release(obj);
        return true;
    }
    memory->state = UNMARKED;
    return false;
}

void initialize_byte_array_stream_vtbl(const object_vtbl_t *prototype) {
    vtbl = *prototype;
    vtbl.inc_ref = inc_ref;
    vtbl.dec_ref = dec_ref;
    vtbl.finalize_last_ref = finalize;
    vtbl.gc_owned_payload = owned_bytes;
    vtbl.mark = mark;
    vtbl.gc_link = gc_link;
    vtbl.visit_gc_edges = visit_edges;
    vtbl.reconcile_swept_edges = reconcile;
    vtbl.drop_swept_reference = drop_reference;
    vtbl.sweep = sweep;
    vtbl.release = release;
}

static operation_result_t
perform(object_t *obj, stream_operation_t op, object_t **args, uint16_t count, thread_t *thread) {
    memory_stream_t *memory = (memory_stream_t *)obj;
    if (op == STREAM_TELL)
        return operation_success(create_integer_object(obj->process, memory->position));
    if (op == STREAM_SEEK) {
        int64_t base = 0;
        if (count == 2) {
            string_value_t value = convert_object_to_string(args[1]);
            if (string_view_equals(VALUE_TO_VIEW(value), VALUE_TO_VIEW(STATIC_STRING(U"current"))))
                base = memory->position;
            else if (string_view_equals(VALUE_TO_VIEW(value), VALUE_TO_VIEW(STATIC_STRING(U"end"))))
                base = (int64_t)get_byte_array_storage(memory->array)->length;
            FREE_STRING(value);
        }
        int64_t offset = get_object_integer_value(args[0]).value;
        if (offset < -base || offset > INT64_MAX - base)
            return operation_exception(get_exception_invalid_argument());
        memory->position = base + offset;
    }
    return operation_success(get_null_object());
}

object_t *byte_array_stream_transfer_source(const stream_object_t *stream) {
    return ((const memory_stream_t *)stream)->array;
}

object_t *create_byte_array_stream_transfer_shell(process_t *process,
                                                  const stream_object_t *source) {
    memory_stream_t *copy = CALLOC(sizeof(*copy));
    copy->stream.base = (object_t){.process = process, .vtbl = &vtbl};
    copy->stream.kind = source->kind;
    copy->stream.capabilities = source->capabilities;
    copy->stream.perform = perform;
    copy->position = ((const memory_stream_t *)source)->position;
    copy->refs = 1;
    add_object_to_list(&process->objects, &copy->stream.base);
    return &copy->stream.base;
}

void link_byte_array_stream_transfer(object_t *shell, object_t *array) {
    memory_stream_t *copy = (memory_stream_t *)shell;
    if (array) {
        INCREF(array);
        copy->array = array;
    }
}

operation_result_t
open_byte_array_stream(object_t *array, object_t **args, uint16_t count, thread_t *thread) {
    if (count || !get_byte_array_storage(array))
        return operation_exception(get_exception_invalid_argument());
    get_byte_stream_proto();
    memory_stream_t *memory = CALLOC(sizeof(*memory));
    memory->stream.base.vtbl = &vtbl;
    memory->stream.base.process = array->process;
    memory->stream.kind = STREAM_KIND_BYTE;
    memory->stream.capabilities = STREAM_READABLE | STREAM_WRITABLE | STREAM_SEEKABLE;
    memory->stream.perform = perform;
    memory->refs = 1;
    INCREF(array);
    memory->array = array;
    add_object_to_list(&array->process->objects, &memory->stream.base);
    return operation_success(&memory->stream.base);
}

operation_result_t transfer_byte_array_stream(stream_object_t *stream,
                                              stream_operation_t op,
                                              const byte_buffer_t *input,
                                              uint64_t count,
                                              thread_t *thread) {
    memory_stream_t *memory = (memory_stream_t *)stream;
    /* Observing the write source may have suspended this call. */
    if (!memory->array)
        return operation_exception(get_exception_invalid_operation());
    uint64_t position = (uint64_t)memory->position;
    if (op == STREAM_WRITE || op == STREAM_WRITE_BYTE) {
        if (!write_byte_array_bytes(memory->array, position, input))
            return operation_exception(get_exception_invalid_argument());
        memory->position += (int64_t)input->length;
        INCREF(&stream->base);
        return operation_success(&stream->base);
    }
    const byte_buffer_t *storage = get_byte_array_storage(memory->array);
    size_t available = position < storage->length ? storage->length - (size_t)position : 0;
    size_t length = count < available ? (size_t)count : available;
    const uint8_t *bytes = length ? storage->data + (size_t)position : NULL;
    operation_result_t result;
    if (op == STREAM_READ_BYTE)
        result = operation_success(length ? create_integer_object(stream->base.process, *bytes)
                                          : get_null_object());
    else
        result = create_byte_array_literal(thread, bytes, length);
    if (!result.is_exception)
        memory->position += (int64_t)length;
    return result;
}

void close_marked_byte_array_stream(stream_object_t *source) {
    memory_stream_t *memory = (memory_stream_t *)source;
    if (memory->state == MARKED && memory->array) {
        drop_swept_reference(source->base.process, memory->array);
        memory->array = NULL;
    }
}

int read_byte_array_chunk(void *payload, uint8_t *out, size_t capacity, size_t *used) {
    memory_stream_t *memory = payload;
    const byte_buffer_t *storage = get_byte_array_storage(memory->array);
    uint64_t position = (uint64_t)memory->position;
    size_t available = position < storage->length ? storage->length - (size_t)position : 0;
    *used = available < capacity ? available : capacity;
    if (*used) {
        memcpy(out, storage->data + (size_t)position, *used);
        memory->position += (int64_t)*used;
    }
    return 0;
}
