/** @file stream.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Built-in stream hierarchy, capability snapshots and receiver-aware dispatch.
 */
#include "stream.h"

#include "analysis/lattice.h"
#include "builtin_function.h"
#include "byte_array_stream.h"
#include "common_methods.h"
#include "encoded_stream.h"
#include "file_stream.h"
#include "lib/memory/allocate.h"
#include "module_files.h"
#include "vm/gc_protocol.h"

#include <stdatomic.h>
#include <stdlib.h>

static operation_result_t invalid_operation(void) {
    return operation_exception(get_exception_invalid_operation());
}

static operation_result_t invalid_argument(void) {
    return operation_exception(get_exception_invalid_argument());
}

static operation_result_t self(object_t *receiver) {
    INCREF(receiver);
    return operation_success(receiver);
}

static bool concrete(const stream_object_t *stream) {
    return stream->control || is_byte_array_stream(stream) || is_encoded_stream(stream);
}

bool stream_is_open(const stream_object_t *stream) {
    if (stream->control)
        return resource_control_state(stream->control) == RESOURCE_OPEN;
    if (is_encoded_stream(stream))
        return encoded_memory_stream_open(stream);
    return is_byte_array_stream(stream) && byte_array_stream_open(stream);
}

static operation_result_t
close_stream(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    if (count)
        return invalid_argument();
    if (receiver->vtbl->type != TYPE_STREAM)
        return invalid_operation();
    stream_object_t *stream = (stream_object_t *)receiver;
    if (is_byte_array_stream(stream)) {
        close_byte_array_stream(stream);
        return operation_success(get_null_object());
    }
    if (!stream->control && is_encoded_stream(stream)) {
        close_encoded_memory_stream(stream);
        return operation_success(get_null_object());
    }
    resource_control_t *control = stream->control;
    if (!control)
        return invalid_operation();
    if (resource_control_state(control) != RESOURCE_OPEN)
        return operation_success(get_null_object());
    process_t *p = thread->process;
    module_initializer_pause_t pause = {0};
    if (os_mutex_depth(p->initialization_mutex) && !pause_module_initializer(p, &pause))
        return invalid_operation();
    resource_cleanup_batch_t batch = {0};
    os_mutex_t *gate = encoded_stream_gate(stream);
    const byte_stream_backend_t *backend =
        (stream->capabilities & STREAM_WRITABLE) ? stream->bytes : NULL;
    if (!request_resource_close(control, &batch)) {
        resume_module_initializer(&pause);
        return operation_success(get_null_object());
    }
    retain_resource_control(control);
    gc_participant_t *wait = gc_call_wait_begin(thread);
    size_t depth = process_execution_suspend(p);
    if (gate && lock_os_mutex(gate) != OS_THREAD_OK)
        abort();
    int flush_status = gate && backend && backend->flush
                           ? flush_before_resource_close(control, backend->flush)
                           : 0;
    drain_resource_cleanup_batch(&batch);
    int status;
    if (!wait_resource_closed(control, &status))
        abort();
    if (gate && unlock_os_mutex(gate) != OS_THREAD_OK)
        abort();
    release_resource_control(control, NULL);
    process_execution_resume(p, depth);
    resume_module_initializer(&pause);
    gc_call_wait_end(wait);
    if (flush_status)
        return backend->error ? operation_exception(backend->error(p, flush_status))
                              : invalid_operation();
    if (status)
        return stream->close_error ? operation_exception(stream->close_error(p, status))
                                   : invalid_operation();
    return operation_success(get_null_object());
}

static bool valid_origin(object_t *value) {
    if (value->vtbl->type != TYPE_STRING)
        return false;
    string_value_t string = convert_object_to_string(value);
    string_view_t origin = VALUE_TO_VIEW(string);
    bool valid = string_view_equals(origin, VALUE_TO_VIEW(STATIC_STRING(U"begin")))
                 || string_view_equals(origin, VALUE_TO_VIEW(STATIC_STRING(U"current")))
                 || string_view_equals(origin, VALUE_TO_VIEW(STATIC_STRING(U"end")));
    FREE_STRING(string);
    return valid;
}

static operation_result_t dispatch(object_t *receiver,
                                   stream_kind_t kind,
                                   stream_operation_t op,
                                   object_t **args,
                                   uint16_t count,
                                   thread_t *thread) {
    if (receiver->vtbl->type != TYPE_STREAM)
        return invalid_operation();
    stream_object_t *stream = (stream_object_t *)receiver;
    if (!stream_is_open(stream) || stream->kind == STREAM_KIND_CLOSEABLE
        || (kind != STREAM_KIND_BASE && stream->kind != kind))
        return invalid_operation();
    if (kind == STREAM_KIND_BYTE && op != STREAM_SEEK && op != STREAM_TELL)
        return perform_byte_stream_io(stream, op, args, count, thread);
    unsigned needed;
    switch (op) {
        case STREAM_FLUSH:
            if (count)
                return invalid_argument();
            if (!(stream->capabilities & STREAM_WRITABLE))
                return self(receiver);
            if (stream->bytes && stream->bytes->flush)
                return perform_byte_stream_io(stream, op, args, count, thread);
            needed = STREAM_WRITABLE;
            break;
        case STREAM_READ:
            if (count != 1 || !is_integer_object(args[0])
                || get_object_integer_value(args[0]).value < 0)
                return invalid_argument();
            needed = STREAM_READABLE;
            break;
        case STREAM_WRITE:
            if (count != 1 || args[0]->vtbl->type != TYPE_STRING)
                return invalid_argument();
            needed = STREAM_WRITABLE;
            break;
        case STREAM_SEEK:
            if (!count || count > 2 || !is_integer_object(args[0])
                || (count == 2 && !valid_origin(args[1])))
                return invalid_argument();
            needed = STREAM_SEEKABLE;
            break;
        case STREAM_TELL:
            if (count)
                return invalid_argument();
            needed = STREAM_SEEKABLE;
            break;
        case STREAM_READ_ALL:
        case STREAM_READ_CHAR:
        case STREAM_READ_LINE:
            if (count)
                return invalid_argument();
            needed = STREAM_READABLE;
            break;
        case STREAM_WRITE_CHAR:
            if (count != 1 || !is_character_object(args[0]))
                return invalid_argument();
            needed = STREAM_WRITABLE;
            break;
        case STREAM_LINE_ENDING:
            if (!is_encoded_stream(stream))
                return invalid_operation();
            if (count != 1 || args[0]->vtbl->type != TYPE_STRING)
                return invalid_argument();
            needed = 0;
            break;
        case STREAM_WRITE_LINE:
            if (count > 1 || (count && args[0]->vtbl->type != TYPE_STRING))
                return invalid_argument();
            needed = STREAM_WRITABLE;
            break;
        default:
            return invalid_operation();
    }
    if ((needed && !(stream->capabilities & needed)) || !stream->perform)
        return invalid_operation();
    operation_result_t result = stream->perform(receiver, op, args, count, thread);
    if (result.is_exception)
        return result;
    switch (op) {
        case STREAM_FLUSH:
        case STREAM_WRITE:
        case STREAM_WRITE_LINE:
        case STREAM_WRITE_CHAR:
        case STREAM_LINE_ENDING:
        case STREAM_SEEK:
            DECREF(result.value);
            return self(receiver);
        default:
            return result;
    }
}

static operation_result_t detached(object_t **args, uint16_t count, thread_t *thread) {
    return invalid_operation();
}

static const lattice_element_t *
interpret(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return make_top_element();
}

#define STREAM_METHOD(name, family, op)                                                            \
    static operation_result_t name(object_t *receiver,                                             \
                                   object_t **args,                                                \
                                   uint16_t count,                                                 \
                                   thread_t *thread) {                                             \
        return dispatch(receiver, family, op, args, count, thread);                                \
    }
STREAM_METHOD(flush, STREAM_KIND_BASE, STREAM_FLUSH)
STREAM_METHOD(byte_read, STREAM_KIND_BYTE, STREAM_READ)
STREAM_METHOD(byte_write, STREAM_KIND_BYTE, STREAM_WRITE)
STREAM_METHOD(read_one, STREAM_KIND_BYTE, STREAM_READ_BYTE)
STREAM_METHOD(read_all, STREAM_KIND_BYTE, STREAM_READ_ALL)
STREAM_METHOD(write_one, STREAM_KIND_BYTE, STREAM_WRITE_BYTE)
STREAM_METHOD(seek, STREAM_KIND_BYTE, STREAM_SEEK)
STREAM_METHOD(byte_tell, STREAM_KIND_BYTE, STREAM_TELL)
STREAM_METHOD(read_char, STREAM_KIND_TEXT, STREAM_READ_CHAR)
STREAM_METHOD(write_char, STREAM_KIND_TEXT, STREAM_WRITE_CHAR)
STREAM_METHOD(text_read_all, STREAM_KIND_TEXT, STREAM_READ_ALL)
STREAM_METHOD(text_read, STREAM_KIND_TEXT, STREAM_READ)
STREAM_METHOD(text_write, STREAM_KIND_TEXT, STREAM_WRITE)
STREAM_METHOD(read_line, STREAM_KIND_TEXT, STREAM_READ_LINE)
STREAM_METHOD(line_ending, STREAM_KIND_TEXT, STREAM_LINE_ENDING)
STREAM_METHOD(write_line, STREAM_KIND_TEXT, STREAM_WRITE_LINE)
#undef STREAM_METHOD

typedef struct {
    const gchar_t *key;
    stream_kind_t owner;
    unsigned capability;
    builtin_function_t method;
} member_t;

/* A flag has no executor. Capability zero denotes the closed flag. */
#define STREAM_MEMBER(owner, key, label, fn, wait)                                                 \
    {                                                                                              \
        U##key, owner, 0, {                                                                        \
            .reviewed_wait = wait, .name = U##label, .execute = detached, .execute_method = fn,    \
            .effects = BUILTIN_EFFECT_BINDINGS, .interpret = interpret                             \
        }                                                                                          \
    }

#define METHOD(owner, key, label, fn) STREAM_MEMBER(owner, key, label, fn, false)
#define WAIT_METHOD(owner, key, label, fn) STREAM_MEMBER(owner, key, label, fn, true)
static const member_t members[] = {
    {U"closed", STREAM_KIND_CLOSEABLE, 0, {0}},
    WAIT_METHOD(STREAM_KIND_CLOSEABLE, "close", "Closeable.close", close_stream),
    {U"canRead", STREAM_KIND_BASE, STREAM_READABLE, {0}},
    {U"canWrite", STREAM_KIND_BASE, STREAM_WRITABLE, {0}},
    WAIT_METHOD(STREAM_KIND_BASE, "flush", "Stream.flush", flush),
    {U"canSeek", STREAM_KIND_BYTE, STREAM_SEEKABLE, {0}},
    METHOD(STREAM_KIND_BYTE, "encodedAs", "ByteStream.encodedAs", open_encoded_stream),
    WAIT_METHOD(STREAM_KIND_BYTE, "read", "ByteStream.read", byte_read),
    WAIT_METHOD(STREAM_KIND_BYTE, "write", "ByteStream.write", byte_write),
    WAIT_METHOD(STREAM_KIND_BYTE, "readByte", "ByteStream.readByte", read_one),
    WAIT_METHOD(STREAM_KIND_BYTE, "readAll", "ByteStream.readAll", read_all),
    WAIT_METHOD(STREAM_KIND_BYTE, "writeByte", "ByteStream.writeByte", write_one),
    WAIT_METHOD(STREAM_KIND_BYTE, "seek", "ByteStream.seek", seek),
    WAIT_METHOD(STREAM_KIND_BYTE, "tell", "ByteStream.tell", byte_tell),
    WAIT_METHOD(STREAM_KIND_TEXT, "readChar", "StringStream.readChar", read_char),
    WAIT_METHOD(STREAM_KIND_TEXT, "writeChar", "StringStream.writeChar", write_char),
    WAIT_METHOD(STREAM_KIND_TEXT, "readAll", "StringStream.readAll", text_read_all),
    WAIT_METHOD(STREAM_KIND_TEXT, "read", "StringStream.read", text_read),
    WAIT_METHOD(STREAM_KIND_TEXT, "write", "StringStream.write", text_write),
    WAIT_METHOD(STREAM_KIND_TEXT, "readLine", "StringStream.readLine", read_line),
    WAIT_METHOD(STREAM_KIND_TEXT, "lineEnding", "StringStream.lineEnding", line_ending),
    WAIT_METHOD(STREAM_KIND_TEXT, "writeLine", "StringStream.writeLine", write_line),
};
#undef METHOD
#undef WAIT_METHOD
#undef STREAM_MEMBER

enum {
    member_count = sizeof(members) / sizeof(*members)
};

static bool instance_owns(stream_kind_t kind, const member_t *member) {
    return !member->method.execute
           && (member->owner == STREAM_KIND_CLOSEABLE || member->owner == kind
               || (member->owner == STREAM_KIND_BASE && kind != STREAM_KIND_CLOSEABLE));
}

static bool owns_member(const stream_object_t *stream, const member_t *member) {
    return concrete(stream) ? instance_owns(stream->kind, member) : member->owner == stream->kind;
}

typedef struct {
    object_t *keys[member_count];
    size_t count;
} stream_keys_t;

static stream_keys_t keys[2][4]; /* prototype/instance, then stream kind */
static object_t *names[member_count], *methods[member_count];

static object_array_t get_keys(const object_t *obj) {
    const stream_object_t *stream = (const stream_object_t *)obj;
    stream_keys_t *row = &keys[concrete(stream)][stream->kind];
    return (object_array_t){row->keys, row->count};
}

static object_t *get_property(const object_t *obj, const object_t *key) {
    if (key->vtbl->type != TYPE_STRING)
        return NULL;
    const stream_object_t *stream = (const stream_object_t *)obj;
    for (size_t i = 0; i < member_count; ++i) {
        const member_t *member = &members[i];
        if (!owns_member(stream, member) || compare_objects_using_vtbl(key, names[i]))
            continue;
        if (methods[i])
            return methods[i];
        bool open = stream_is_open(stream);
        return get_boolean_object(
            member->capability ? open && (stream->capabilities & member->capability) : !open);
    }
    return NULL;
}

static object_vtbl_t vtbl;
static stream_object_t prototypes[] = {
    [STREAM_KIND_CLOSEABLE] = {.base.vtbl = &vtbl, .kind = STREAM_KIND_CLOSEABLE},
    [STREAM_KIND_BASE] = {.base.vtbl = &vtbl, .kind = STREAM_KIND_BASE},
    [STREAM_KIND_BYTE] = {.base.vtbl = &vtbl, .kind = STREAM_KIND_BYTE},
    [STREAM_KIND_TEXT] = {.base.vtbl = &vtbl, .kind = STREAM_KIND_TEXT},
};

static object_t *chains[2][4] = {
    {&prototypes[STREAM_KIND_BYTE].base,
     &prototypes[STREAM_KIND_BASE].base,
     &prototypes[STREAM_KIND_CLOSEABLE].base},
    {&prototypes[STREAM_KIND_TEXT].base,
     &prototypes[STREAM_KIND_BASE].base,
     &prototypes[STREAM_KIND_CLOSEABLE].base},
};

/* Static prototypes are shared even by processes with independent execution locks. */
static object_t *prototype(stream_kind_t kind) {
    static atomic_int ready;
    if (atomic_load(&ready) != 2) {
        int initial = 0;
        if (atomic_compare_exchange_strong(&ready, &initial, 1)) {
            static object_static_string_t strings[member_count];
            static builtin_function_object_t functions[member_count];
            chains[0][3] = chains[1][3] = get_root_object();
            for (size_t i = 0; i < member_count; ++i) {
                const member_t *member = &members[i];
                names[i] = get_static_string_object(&strings[i], member->key);
                if (member->method.execute)
                    methods[i] = get_builtin_function_object(&functions[i], &member->method);
                stream_keys_t *own = &keys[0][member->owner];
                own->keys[own->count++] = names[i];
                for (stream_kind_t k = STREAM_KIND_CLOSEABLE; k <= STREAM_KIND_TEXT; ++k) {
                    if (instance_owns(k, member)) {
                        stream_keys_t *flags = &keys[1][k];
                        flags->keys[flags->count++] = names[i];
                    }
                }
            }
            initialize_encoded_stream_vtbl(&vtbl);
            initialize_file_stream_vtbl(&vtbl);
            initialize_byte_array_stream_vtbl(&vtbl);
            atomic_store(&ready, 2);
        } else {
            while (atomic_load(&ready) != 2) { /* Another process is initializing the table. */
            }
        }
    }
    return &prototypes[kind].base;
}

object_t *get_closeable_proto(void) {
    return prototype(STREAM_KIND_CLOSEABLE);
}

object_t *get_stream_proto(void) {
    return prototype(STREAM_KIND_BASE);
}

object_t *get_byte_stream_proto(void) {
    return prototype(STREAM_KIND_BYTE);
}

object_t *get_string_stream_proto(void) {
    return prototype(STREAM_KIND_TEXT);
}

static object_array_t get_topology(const object_t *obj) {
    const stream_object_t *stream = (const stream_object_t *)obj;
    object_t **chain = chains[stream->kind == STREAM_KIND_TEXT];
    size_t first = stream->kind == STREAM_KIND_CLOSEABLE ? 2
                   : stream->kind == STREAM_KIND_BASE    ? 1
                                                         : 0;
    if (!concrete(stream))
        ++first;
    return (object_array_t){chain + first, 4 - first};
}

static object_array_t get_prototypes(const object_t *obj) {
    return (object_array_t){get_topology(obj).items, 1};
}

static object_vtbl_t vtbl = {.type = TYPE_STREAM,
                             .inc_ref = stub_memory_function,
                             .dec_ref = stub_memory_function,
                             .sweep = no_sweep,
                             .release = stub_memory_function,
                             .compare = compare_object_addresses,
                             .clone = clone_singleton,
                             .to_string = common_to_string,
                             .to_string_notation = common_to_string_notation,
                             .get_prototypes = get_prototypes,
                             .get_topology = get_topology,
                             .get_keys = get_keys,
                             .get_property = get_property,
                             .create_property = create_property_on_immutable,
                             .set_property = set_property_on_immutable,
                             .get_index = common_get_index,
                             .set_index = common_set_index,
                             .bitwise_not = stub_unary_operation,
                             .bitwise_and = stub_bitwise,
                             .bitwise_or = stub_bitwise,
                             .bitwise_xor = stub_bitwise,
                             .shift_left = stub_bitwise,
                             .shift_right = stub_bitwise,
                             .unary_plus = stub_unary_operation,
                             .unary_minus = stub_unary_operation,
                             .increment = stub_unary_operation,
                             .decrement = stub_unary_operation,
                             .add = stub_add,
                             .subtract = stub_subtract,
                             .multiply = stub_multiply,
                             .divide = stub_divide,
                             .modulo = stub_modulo,
                             .power = stub_power,
                             .less = common_less,
                             .less_or_equal = common_less_or_equal,
                             .greater = common_greater,
                             .greater_or_equal = common_greater_or_equal,
                             .equal = common_equal,
                             .not_equal = common_not_equal,
                             .get_boolean_value = stub_get_boolean_value,
                             .get_integer_value = stub_get_integer_value,
                             .get_real_value = stub_get_real_value,
                             .call = stub_call};
