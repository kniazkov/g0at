/** @file process_object.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Process prototype, current instance, and owned cold child handles.
 */

#include "process_object.h"

#include "analysis/lattice.h"
#include "array.h"
#include "builtin_function.h"
#include "common_methods.h"
#include "gc_refcount.h"
#include "lib/memory/allocate.h"
#include "object_state.h"
#include "thread.h"
#include "vm/cold_child.h"
#include "vm/vm.h"

typedef struct {
    object_t base;
    cold_child_t *child; /**< Owned independent cold VM; never a managed parent edge. */
    process_completion_t *completion;
    gc_refcount_t refs;
    object_state_t state;
    object_t *gc_next;
} created_process_t;

static object_vtbl_t created_vtbl;
static object_t *create_handle(process_t *parent, cold_child_t *child);

cold_child_t *created_process_child(object_t *object) {
    return object && object->vtbl == &created_vtbl ? ((created_process_t *)object)->child : NULL;
}

process_completion_t *created_process_completion(object_t *object) {
    return object && object->vtbl == &created_vtbl ? ((created_process_t *)object)->completion
                                                   : NULL;
}

static operation_result_t detached_create(object_t **args, uint16_t count, thread_t *thread) {
    return operation_exception(get_exception_invalid_operation());
}

static operation_result_t
create(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    process_t *parent = thread->process;
    if (receiver != &parent->process_proto.base)
        return operation_exception(get_exception_invalid_operation());
    if (!count)
        return operation_exception(get_exception_invalid_argument());
    cold_child_t *child = NULL;
    cold_child_status_t status = prepare_cold_child_from_entry(parent, args[0], &child);
    if (status != COLD_CHILD_OK)
        return operation_exception(status == COLD_CHILD_INVALID_ENTRY
                                           || status == COLD_CHILD_INVALID_SOURCE
                                       ? get_exception_invalid_argument()
                                       : get_exception_invalid_operation());
    /* Source default code is distinct from the actual selected entry image.
       Additional retained/module images are resolved by their own provenance. */
    const bytecode_t *source = vm_entry_bytecode(parent, parent->module);
    process_arguments_status_t copied =
        capture_cold_child_arguments(child,
                                     parent,
                                     source,
                                     (object_array_t){args + 1, count - 1},
                                     NULL,
                                     NULL);
    if (copied != PROCESS_ARGUMENTS_OK) {
        destroy_cold_child(child);
        return operation_exception(copied == PROCESS_ARGUMENTS_UNSUPPORTED
                                           || copied == PROCESS_ARGUMENTS_INVALID
                                       ? get_exception_invalid_argument()
                                       : get_exception_invalid_operation());
    }
    object_t *handle = create_handle(parent, child);
    if (!handle) {
        destroy_cold_child(child);
        return operation_exception(get_exception_invalid_operation());
    }
    return operation_success(handle);
}

static operation_result_t detached_current(object_t **args, uint16_t count, thread_t *thread) {
    return operation_exception(get_exception_invalid_operation());
}

static operation_result_t
current(object_t *receiver, object_t **args, uint16_t count, thread_t *thread) {
    if (receiver != &thread->process->process_proto.base)
        return operation_exception(get_exception_invalid_operation());
    if (count)
        return operation_exception(get_exception_invalid_argument());
    return operation_success(&thread->process->current_process.base);
}

static const lattice_element_t *
interpret_current(abstract_state_t *state, const lattice_element_t *const *args, size_t count) {
    return make_top_element();
}

static object_t *get_current_method(void) {
    static builtin_function_object_t storage;
    static const builtin_function_t method = {.name = U"Process.current",
                                              .execute = detached_current,
                                              .execute_method = current,
                                              .interpret = interpret_current,
                                              .get_object = get_current_method};
    return get_builtin_function_object(&storage, &method);
}

static object_t *get_create_method(void) {
    static builtin_function_object_t storage;
    static const builtin_function_t method = {.name = U"Process.create",
                                              .execute = detached_create,
                                              .execute_method = create,
                                              .interpret = interpret_current,
                                              .get_object = get_create_method};
    return get_builtin_function_object(&storage, &method);
}

static bool is_prototype(const object_t *obj) {
    return obj == &obj->process->process_proto.base;
}

static object_array_t get_prototypes(const object_t *obj) {
    if (is_prototype(obj))
        return common_get_prototypes(obj);
    return (object_array_t){obj->process->process_topology, 1};
}

static object_array_t get_topology(const object_t *obj) {
    if (is_prototype(obj))
        return common_get_topology(obj);
    return (object_array_t){obj->process->process_topology, 2};
}

/** Only the prototype defines current/create; an opaque created handle has no
 * own argument array in the parent heap. */
static object_array_t get_keys(const object_t *obj) {
    static object_static_string_t arguments_key, current_key, create_key;
    static object_t *keys[3];
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        keys[0] = get_static_string_object(&arguments_key, U"arguments");
        keys[1] = get_static_string_object(&current_key, U"current");
        keys[2] = get_static_string_object(&create_key, U"create");
        finish_static_publication(&ready);
    }
    if (obj->vtbl == &created_vtbl)
        return (object_array_t){0};
    return (object_array_t){keys, is_prototype(obj) ? 3 : 1};
}

static object_t *get_property(const object_t *obj, const object_t *key) {
    if (key->vtbl->type != TYPE_STRING)
        return NULL;
    object_array_t keys = get_keys(obj);
    if (!keys.size)
        return NULL;
    if (!compare_objects_using_vtbl(key, keys.items[0])) {
        process_t *owner = obj->process;
        process_object_t *target =
            is_prototype(obj) ? &owner->process_proto : &owner->current_process;
        if (!target->arguments)
            target->arguments = create_read_only_array_object(owner, (object_array_t){0});
        return target->arguments;
    }
    if (keys.size == 3) {
        if (!compare_objects_using_vtbl(key, keys.items[1]))
            return get_current_method();
        if (!compare_objects_using_vtbl(key, keys.items[2]))
            return get_create_method();
    }
    return NULL;
}

/** Both objects live inside process_t. The GC traces their array slots directly. */
static object_vtbl_t vtbl = {.type = TYPE_OTHER,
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

/* A created handle is ordinary managed parent storage, but only owns native
 * state at this stage. A cold child cannot own live workers, foreign handles,
 * parent roots or configured stream/callback values. All three release paths
 * therefore reclaim its independent VM without running a program or callback. */
static void release_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    destroy_cold_child(created->child);
    release_process_completion(created->completion);
    remove_object_from_list(&object->process->objects, object);
    FREE(created);
}

static void retain_created(object_t *object) {
    retain_gc_ref(&((created_process_t *)object)->refs);
}

static void drop_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    if (created->state != DYING && release_gc_ref(&created->refs)) {
        created->state = DYING;
        enqueue_last_ref_release(object);
    }
}

static void mark_created(object_t *object, object_t **pending) {
    created_process_t *created = (created_process_t *)object;
    /* No parent-managed outgoing edge exists in this stage. Mark a leaf
       without enqueueing it for the non-leaf tracing visitor. */
    if (created->state == UNMARKED)
        created->state = MARKED;
}

static object_t **created_gc_link(object_t *object) {
    return &((created_process_t *)object)->gc_next;
}

static void drop_swept_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    if (created->state == MARKED)
        drop_swept_gc_ref(&created->refs);
}

static bool sweep_created(object_t *object) {
    created_process_t *created = (created_process_t *)object;
    if (created->state == UNMARKED) {
        release_created(object);
        return true;
    }
    created->state = UNMARKED;
    return false;
}

static size_t created_payload(const object_t *object) {
    return sizeof(created_process_t);
}

static object_t *create_handle(process_t *parent, cold_child_t *child) {
    process_completion_t *completion = create_process_completion();
    if (!completion)
        return NULL;
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        created_vtbl = vtbl;
        created_vtbl.inc_ref = retain_created;
        created_vtbl.dec_ref = drop_created;
        created_vtbl.finalize_last_ref = release_created;
        created_vtbl.mark = mark_created;
        created_vtbl.gc_link = created_gc_link;
        created_vtbl.drop_swept_reference = drop_swept_created;
        created_vtbl.sweep = sweep_created;
        created_vtbl.release = release_created;
        created_vtbl.gc_owned_payload = created_payload;
        finish_static_publication(&ready);
    }
    created_process_t *created = CALLOC(sizeof(*created));
    created->base = (object_t){.vtbl = &created_vtbl, .process = parent};
    created->child = child;
    created->completion = completion;
    created->refs = 1;
    add_object_to_list(&parent->objects, &created->base);
    return &created->base;
}

void init_process_objects(process_t *process) {
    process->process_proto.base = (object_t){.vtbl = &vtbl, .process = process};
    process->current_process.base = (object_t){.vtbl = &vtbl, .process = process};
    process->process_topology[0] = &process->process_proto.base;
    process->process_topology[1] = get_root_object();
}
