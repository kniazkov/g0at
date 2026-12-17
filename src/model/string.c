/**
 * @file string.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementations of an object representing a string.
 */

#include "common_methods.h"
#include "gc_refcount.h"
#include "lib/collections/comparison.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "object.h"
#include "object_state.h"
#include "process.h"

#include <assert.h>

/**
 * @brief A dynamic string object.
 *
 * Dynamic strings are also immutable but are created at runtime, typically as a result of string
 * operations.
 */
typedef struct {
    object_t base;        ///< The base object that provides common functionality.
    gc_refcount_t refs;   ///< Reference count used for garbage collection.
    object_state_t state; ///< The state of the object (e.g., unmarked, marked, or zombie).
    string_view_t string; ///< The string.
} object_dynamic_string_t;

/** @brief Preserve the existing String key enumeration for string values. */
static object_array_t get_keys(const object_t *obj) {
    return get_object_keys(get_string_proto());
}

/** @brief Releases or clears a dynamic string object. */
static void release_or_clear(object_dynamic_string_t *dsobj) {
    FREE((gchar_t *)(dsobj->string.data));
    remove_object_from_list(&dsobj->base.process->objects, &dsobj->base);
    if (!try_pool_object(&dsobj->base.process->dynamic_strings, &dsobj->base, sizeof(*dsobj))) {
        FREE(dsobj);
    } else {
        dsobj->refs = 0;
        dsobj->state = ZOMBIE;
        dsobj->string = (string_view_t){NULL, 0};
    }
}

/** @brief Implements @ref object_vtbl_t::inc_ref. */
static void inc_ref(object_t *obj) {
    object_dynamic_string_t *dsobj = (object_dynamic_string_t *)obj;
    assert(dsobj->state != ZOMBIE);
    retain_gc_ref(&dsobj->refs);
}

/** @brief Implements @ref object_vtbl_t::dec_ref. */
static void dec_ref(object_t *obj) {
    object_dynamic_string_t *dsobj = (object_dynamic_string_t *)obj;
    assert(dsobj->state != ZOMBIE);
    if (release_gc_ref(&dsobj->refs)) {
        release_or_clear(dsobj);
    }
}

/** @brief Implements @ref object_vtbl_t::mark. */
static void mark(object_t *obj, object_t **pending) {
    (void)pending;
    object_dynamic_string_t *dsobj = (object_dynamic_string_t *)obj;
    assert(dsobj->state != ZOMBIE);
    dsobj->state = MARKED;
}

/** @brief Subtracts a swept edge while a traced owner keeps the value alive. */
static void drop_marked_reference(object_t *obj) {
    object_dynamic_string_t *string = (object_dynamic_string_t *)obj;
    if (string->state == MARKED)
        drop_swept_gc_ref(&string->refs);
}

/** @brief Implements @ref object_vtbl_t::sweep. */
static bool sweep(object_t *obj) {
    object_dynamic_string_t *dsobj = (object_dynamic_string_t *)obj;
    assert(dsobj->state != ZOMBIE);
    if (dsobj->state == UNMARKED) {
        release_or_clear(dsobj);
        return true;
    } else {
        dsobj->state = UNMARKED;
        return false;
    }
}

/** @brief Implements @ref object_vtbl_t::release. */
static void release(object_t *obj) {
    object_dynamic_string_t *dsobj = (object_dynamic_string_t *)obj;
    if (dsobj->state == ZOMBIE)
        remove_pooled_object(&obj->process->dynamic_strings, obj, sizeof(object_dynamic_string_t));
    else
        remove_object_from_list(&obj->process->objects, obj);
    FREE((gchar_t *)(dsobj->string.data));
    FREE(obj);
}

/** @brief Implements @ref object_vtbl_t::compare. */
static int compare(const object_t *obj1, const object_t *obj2) {
    string_value_t first = convert_object_to_string(obj1);
    string_value_t second = convert_object_to_string(obj2);
    comparison_order_t order = compare_strings(VALUE_TO_VIEW(first), VALUE_TO_VIEW(second));
    int result = order == ORDER_LESS ? -1 : order == ORDER_GREATER ? 1 : 0;
    FREE_STRING(first);
    FREE_STRING(second);
    return result;
}

/** @brief Implements @ref object_vtbl_t::clone. */
static object_t *clone(process_t *process, object_t *obj) {
    if (process == obj->process) {
        INCREF(obj);
        return obj;
    }
    string_value_t value = convert_object_to_string(obj);
    return create_string_object(process, value);
}

/** @brief Implements @ref object_vtbl_t::to_string. */
static string_value_t static_to_string(const object_t *obj) {
    object_static_string_t *stsobj = (object_static_string_t *)obj;
    return VIEW_TO_VALUE(stsobj->string);
}

/** @brief Implements @ref object_vtbl_t::to_string. */
static string_value_t dynamic_to_string(const object_t *obj) {
    object_dynamic_string_t *dsobj = (object_dynamic_string_t *)obj;
    return VIEW_TO_VALUE(dsobj->string);
}

/** @brief Implements @ref object_vtbl_t::to_string_notation. */
static string_value_t to_string_notation(const object_t *obj) {
    string_value_t value = convert_object_to_string(obj);
    return string_to_string_notation(U"", value);
}

/** @brief Array of prototypes for the string object. */
static object_t *prototypes[1];

/** @brief Implements @ref object_vtbl_t::get_prototypes. */
static object_array_t get_prototypes(const object_t *obj) {
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        prototypes[0] = get_string_proto();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = prototypes, .size = 1};
    return result;
}

/** @brief Implements @ref object_vtbl_t::get_topology. */
static object_array_t get_topology(const object_t *obj) {
    static object_t *topology[2] = {0};
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        topology[0] = get_string_proto();
        topology[1] = get_root_object();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = topology, .size = 2};
    return result;
}

/** @brief Implements @ref object_vtbl_t::get_property. */
static object_t *static_get_property(const object_t *obj, const object_t *key) {
    if (key->vtbl->type == TYPE_STRING) {
        object_static_string_t *stsobj = (object_static_string_t *)obj;
        string_value_t key_str = convert_object_to_string(key);
        if (string_view_equals(VALUE_TO_VIEW(key_str), VALUE_TO_VIEW(STATIC_STRING(U"length")))) {
            return get_static_integer_object((int)stsobj->string.length);
        }
    }
    return NULL;
}

/** @brief Implements @ref object_vtbl_t::get_property. */
static object_t *dynamic_get_property(const object_t *obj, const object_t *key) {
    if (key->vtbl->type == TYPE_STRING) {
        object_dynamic_string_t *dsobj = (object_dynamic_string_t *)obj;
        string_value_t key_str = convert_object_to_string(key);
        if (string_view_equals(VALUE_TO_VIEW(key_str), VALUE_TO_VIEW(STATIC_STRING(U"length")))) {
            return create_integer_object(obj->process, (int64_t)dsobj->string.length);
        }
    }
    return NULL;
}

/** @brief Implements @ref object_vtbl_t::add. */
static operation_result_t add(process_t *process, object_t *obj1, object_t *obj2) {
    string_value_t first = convert_object_to_string(obj1);
    if (first.length == 0) {
        if (obj2->vtbl->type == TYPE_STRING) {
            INCREF(obj2);
            return operation_success(obj2);
        }
        return operation_success(create_string_object(process, convert_object_to_string(obj2)));
    }
    string_value_t second = convert_object_to_string(obj2);
    if (second.length == 0) {
        FREE_STRING(second);
        INCREF(obj1);
        return operation_success(obj1);
    }
    string_builder_t builder;
    init_string_builder(&builder, first.length + second.length);
    append_string_value(&builder, first);
    string_value_t result = append_string_value(&builder, second);
    FREE_STRING(second);
    return operation_success(create_string_object(process, result));
}

/** @brief Implements @ref object_vtbl_t::get_boolean_value. */

static bool get_boolean_value(const object_t *obj) {
    string_value_t value = convert_object_to_string(obj);
    return value.length > 0;
}

/** @brief Virtual table defining the behavior of the static string object. */
static object_vtbl_t static_string_vtbl = {.type = TYPE_STRING,
                                           .inc_ref = stub_memory_function,
                                           .dec_ref = stub_memory_function,
                                           .sweep = no_sweep,
                                           .release = stub_memory_function,
                                           .compare = compare,
                                           .clone = clone,
                                           .to_string = static_to_string,
                                           .to_string_notation = to_string_notation,
                                           .get_prototypes = get_prototypes,
                                           .get_topology = get_topology,
                                           .get_keys = get_keys,
                                           .get_property = static_get_property,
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
                                           .add = add,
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
                                           .get_boolean_value = get_boolean_value,
                                           .get_integer_value = stub_get_integer_value,
                                           .get_real_value = stub_get_real_value,
                                           .call = stub_call};

object_t *find_string_prototype_property(string_view_t name) {
    object_static_string_t key = {.base = {.vtbl = &static_string_vtbl}, .string = name};
    object_array_t topology = get_topology(&key.base);
    for (size_t i = 0; i < topology.size; ++i) {
        object_t *property = get_object_property(topology.items[i], &key.base);
        if (property)
            return property;
    }
    return NULL;
}

object_t *get_static_string_object(object_static_string_t *storage, const gchar_t *text) {
    if (claim_static_publication(&storage->publication)) {
        storage->base.vtbl = &static_string_vtbl;
        storage->string = (string_view_t){text, STRLEN(text)};
        finish_static_publication(&storage->publication);
    }
    return &storage->base;
}

/** @brief Macro to declare a static string object and provide access to it. */
#define DECLARE_STATIC_STRING(name, literal)                                                       \
    static object_static_string_t name = {                                                         \
        .base = {.vtbl = &static_string_vtbl},                                                     \
        .string = {(literal), sizeof(literal) / sizeof(gchar_t) - 1}};                             \
    object_t *get_##name() {                                                                       \
        return &name.base;                                                                         \
    }

/** @brief Declares some common static string objects. */
DECLARE_STATIC_STRING(empty_string, U"")
DECLARE_STATIC_STRING(string_exceptions, U"Exceptions")
DECLARE_STATIC_STRING(exception_division_by_zero, U"DIVISION_BY_ZERO")
DECLARE_STATIC_STRING(exception_immutable_object, U"IMMUTABLE_OBJECT")
DECLARE_STATIC_STRING(exception_invalid_argument, U"INVALID_ARGUMENT")
DECLARE_STATIC_STRING(exception_invalid_operation, U"INVALID_OPERATION")
DECLARE_STATIC_STRING(exception_return_outside_function, U"RETURN_OUTSIDE_FUNCTION")
DECLARE_STATIC_STRING(exception_exit_during_initialization, U"EXIT_DURING_INITIALIZATION")
DECLARE_STATIC_STRING(exception_property_already_exists, U"PROPERTY_ALREADY_EXISTS")
DECLARE_STATIC_STRING(exception_property_is_constant, U"PROPERTY_IS_CONSTANT")
DECLARE_STATIC_STRING(exception_property_not_found, U"PROPERTY_NOT_FOUND")
DECLARE_STATIC_STRING(exception_access_denied, U"ACCESS_DENIED")
DECLARE_STATIC_STRING(exception_foreign_object, U"FOREIGN_OBJECT")
DECLARE_STATIC_STRING(exception_uninitialized_declaration, U"UNINITIALIZED_DECLARATION")
DECLARE_STATIC_STRING(string_atan, U"atan")
DECLARE_STATIC_STRING(string_length, U"length")
DECLARE_STATIC_STRING(string_pi, U"pi")
DECLARE_STATIC_STRING(string_print, U"print")
DECLARE_STATIC_STRING(string_sign, U"sign")
DECLARE_STATIC_STRING(string_sqrt, U"sqrt")
DECLARE_STATIC_STRING(string_trim, U"trim")

/** @brief Virtual table defining the behavior of the dynamic string object. */
/** @brief Direct dynamically owned payload in this part of the managed heap. */
static size_t gc_owned_payload(const object_t *obj) {
    const object_dynamic_string_t *string = (const object_dynamic_string_t *)obj;
    return sizeof(*string) + allocation_payload_size(string->string.data);
}

static object_vtbl_t dynamic_string_vtbl = {.type = TYPE_STRING,
                                            .inc_ref = inc_ref,
                                            .dec_ref = dec_ref,
                                            .gc_owned_payload = gc_owned_payload,
                                            .mark = mark,
                                            .sweep = sweep,
                                            .drop_swept_reference = drop_marked_reference,
                                            .release = release,
                                            .compare = compare,
                                            .clone = clone,
                                            .to_string = dynamic_to_string,
                                            .to_string_notation = to_string_notation,
                                            .get_prototypes = get_prototypes,
                                            .get_topology = get_topology,
                                            .get_keys = get_keys,
                                            .get_property = dynamic_get_property,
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
                                            .add = add,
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
                                            .get_boolean_value = get_boolean_value,
                                            .get_integer_value = stub_get_integer_value,
                                            .get_real_value = stub_get_real_value,
                                            .call = stub_call};

object_t *create_string_object(process_t *process, string_value_t value) {
    if (value.length == 0) {
        FREE_STRING(value);
        return get_empty_string();
    }
    object_dynamic_string_t *obj;
    if (process->dynamic_strings.size > 0) {
        obj = (object_dynamic_string_t *)process->dynamic_strings.head;
        remove_pooled_object(&process->dynamic_strings, &obj->base, sizeof(*obj));
    } else {
        obj = (object_dynamic_string_t *)CALLOC(sizeof(object_dynamic_string_t));
        obj->base.vtbl = &dynamic_string_vtbl;
        obj->base.process = process;
    }
    obj->refs = 1;
    obj->state = UNMARKED;
    if (value.should_free) {
        obj->string.data = value.data;
    } else {
        gchar_t *copy = ALLOC((value.length + 1) * sizeof(gchar_t));
        MEMCPY(copy, value.data, value.length);
        copy[value.length] = 0;
        obj->string.data = copy;
    }
    obj->string.length = value.length;
    add_object_to_list(&process->objects, &obj->base);
    return &obj->base;
}
