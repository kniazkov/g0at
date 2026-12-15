/**
 * @file root_context.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Defines the root context for the Goat programming language execution.
 */

#include "array.h"
#include "builtins/registry.h"
#include "byte_array.h"
#include "common_methods.h"
#include "context.h"
#include "lib/collections/pair.h"
#include "lib/strings/string_ext.h"
#include "model/stream.h"
#include "object.h"
#include "process.h"
#include "standard_stream.h"
#include "string_builder.h"

/** @brief Global names of the built-in type prototypes. */
static pair_t type_properties[] = {
    {U"Array", get_array_proto},
    {U"Boolean", get_boolean_proto},
    {U"ByteArray", get_byte_array_proto},
    {U"ByteStream", get_byte_stream_proto},
    {U"Character", get_character_proto},
    {U"Closeable", get_closeable_proto},
    {U"Function", get_function_proto},
    {U"Integer", get_integer_proto},
    {U"Null", get_null_object},
    {U"Number", get_numeric_proto},
    {U"Object", get_root_object},
    {U"Real", get_real_proto},
    {U"Stream", get_stream_proto},
    {U"String", get_string_proto},
    {U"StringBuilder", get_string_builder_proto},
    {U"StringStream", get_string_stream_proto},
};

static const string_value_t process_names[] = {[STANDARD_INPUT] = STATIC_STRING(U"stdin"),
                                               [STANDARD_OUTPUT] = STATIC_STRING(U"stdout"),
                                               [STANDARD_ERROR] = STATIC_STRING(U"stderr"),
                                               [STANDARD_ERROR + 1] = STATIC_STRING(U"argv")};

enum {
    process_key_count = sizeof(process_names) / sizeof(process_names[0])
};

object_array_t get_root_binding_keys(void) {
    enum {
        type_count = sizeof(type_properties) / sizeof(pair_t)
    };

    static object_static_string_t type_names[type_count];
    static object_static_string_t process_keys[process_key_count];
    static object_t *keys[BUILTIN_FUNCTION_COUNT + 2 + type_count + process_key_count];
    static size_t key_count = 0;
    if (key_count == 0) {
        object_array_t builtin = get_builtin_context_keys();
        for (size_t index = 0; index < builtin.size; index++) {
            keys[key_count++] = builtin.items[index];
        }
        for (size_t index = 0; index < type_count; index++) {
            keys[key_count++] =
                get_static_string_object(&type_names[index],
                                         (const gchar_t *)type_properties[index].key);
        }
        for (size_t i = 0; i < process_key_count; ++i)
            keys[key_count++] = get_static_string_object(&process_keys[i], process_names[i].data);
    }
    return (object_array_t){keys, key_count};
}

static object_array_t get_keys(const object_t *obj) {
    object_array_t keys = get_root_binding_keys();
    if (!obj->process)
        keys.size -= process_key_count;
    return keys;
}

/** @brief Implements @ref object_vtbl_t::get_property. */
static object_t *get_property(const object_t *obj, const object_t *key) {
    object_t *value = NULL;
    if (key->vtbl->type == TYPE_STRING) {
        string_value_t key_str = key->vtbl->to_string(key);
        const builtin_function_t *function =
            find_builtin_function((string_view_t){key_str.data, key_str.length});
        if (function)
            return function->get_object();
        if (obj->process) {
            for (size_t i = 0; i < process_key_count; ++i) {
                if (!string_view_equals(VALUE_TO_VIEW(key_str), VALUE_TO_VIEW(process_names[i])))
                    continue;
                if (i <= STANDARD_ERROR)
                    return get_standard_stream(obj->process, (standard_channel_t)i);
                // Empty launches and embedded processes allocate argv only on first access.
                if (!obj->process->script_arguments)
                    obj->process->script_arguments =
                        create_read_only_array_object(obj->process, (object_array_t){0});
                return obj->process->script_arguments;
            }
        }
        static pair_t properties[] = {
            {U"Exceptions", get_exceptions_object},
            {U"pi", get_pi_object}
            // ... add other properties later
        };
        static_object_getter_t getter =
            (static_object_getter_t)binary_search(properties,
                                                  sizeof(properties) / sizeof(pair_t),
                                                  key_str.data,
                                                  string_comparator);
        if (getter) {
            value = getter();
        } else {
            getter = (static_object_getter_t)binary_search(type_properties,
                                                           sizeof(type_properties) / sizeof(pair_t),
                                                           key_str.data,
                                                           string_comparator);
            if (getter) {
                value = getter();
            }
        }
    }
    return value;
}

/** @brief Virtual table defining the behavior of the object containing root context data. */
static object_vtbl_t vtbl = {.type = TYPE_OTHER,
                             .inc_ref = stub_memory_function,
                             .dec_ref = stub_memory_function,
                             .sweep = no_sweep,
                             .release = stub_memory_function,
                             .compare = compare_object_addresses,
                             .clone = clone_singleton,
                             .to_string = common_to_string,
                             .to_string_notation = common_to_string_notation,
                             .get_prototypes = common_get_prototypes,
                             .get_topology = common_get_topology,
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
                             .get_boolean_value = common_get_boolean_value,
                             .get_integer_value = stub_get_integer_value,
                             .get_real_value = stub_get_real_value,
                             .call = stub_call};

/** @brief The singleton instance representing the object containing root context data. */
static object_t root_context_data = {.vtbl = &vtbl};

/** @brief The singleton instance representing the root context. */
static context_t root_context = {.data = &root_context_data,
                                 .jump_address = {BAD_INSTR_INDEX, BAD_INSTR_INDEX},
                                 .ret_value_index = BAD_STACK_INDEX,
                                 .unwinding_index = BAD_STACK_INDEX};

context_t *get_root_context() {
    return &root_context;
}
