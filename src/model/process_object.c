/** @file process_object.c
 * @copyright 2026 Ivan Kniazkov
 * @brief The Process prototype and the current Goat process.
 */

#include "analysis/lattice.h"
#include "array.h"
#include "builtin_function.h"
#include "common_methods.h"
#include "process.h"
#include "thread.h"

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

/** Both objects own arguments. Only the prototype defines current. */
static object_array_t get_keys(const object_t *obj) {
    static object_static_string_t arguments_key, current_key;
    static object_t *keys[2];
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        keys[0] = get_static_string_object(&arguments_key, U"arguments");
        keys[1] = get_static_string_object(&current_key, U"current");
        finish_static_publication(&ready);
    }
    return (object_array_t){keys, is_prototype(obj) ? 2 : 1};
}

static object_t *get_property(const object_t *obj, const object_t *key) {
    if (key->vtbl->type != TYPE_STRING)
        return NULL;
    object_array_t keys = get_keys(obj);
    if (!compare_objects_using_vtbl(key, keys.items[0])) {
        process_t *owner = obj->process;
        process_object_t *target =
            is_prototype(obj) ? &owner->process_proto : &owner->current_process;
        if (!target->arguments)
            target->arguments = create_read_only_array_object(owner, (object_array_t){0});
        return target->arguments;
    }
    if (keys.size == 2 && !compare_objects_using_vtbl(key, keys.items[1]))
        return get_current_method();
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

void init_process_objects(process_t *process) {
    process->process_proto.base = (object_t){.vtbl = &vtbl, .process = process};
    process->current_process.base = (object_t){.vtbl = &vtbl, .process = process};
    process->process_topology[0] = &process->process_proto.base;
    process->process_topology[1] = get_root_object();
}
