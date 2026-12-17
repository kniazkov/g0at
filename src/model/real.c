/**
 * @file real.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of an object representing a real number.
 */
#include "common_methods.h"
#include "gc_refcount.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "object.h"
#include "object_state.h"
#include "process.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

/**
 * @brief A static real number object.
 *
 * Static real numbers are used for mathematical constants and other immutable floating-point values
 * that persist throughout the program execution.
 */
typedef struct {
    object_t base; ///< The base object that provides common functionality.
    double value;  ///< The double-precision floating-point value of the object.
} object_static_real_t;

/** @brief A dynamic real number object. */
typedef struct {
    object_t base;        ///< The base object that provides common functionality.
    gc_refcount_t refs;   ///< Reference count for garbage collection.
    object_state_t state; ///< The state of the object (unmarked, marked, or zombie).
    double value;         ///< The double-precision floating-point value of the object.
} object_dynamic_real_t;

/** @brief Releases or clears a dynamic real number object. */
static void release_or_clear(object_dynamic_real_t *drobj) {
    remove_object_from_list(&drobj->base.process->objects, &drobj->base);
    if (!try_pool_object(&drobj->base.process->real_numbers, &drobj->base, sizeof(*drobj))) {
        FREE(drobj);
    } else {
        drobj->refs = 0;
        drobj->state = ZOMBIE;
        drobj->value = 0;
    }
}

/** @brief Implements @ref object_vtbl_t::inc_ref. */
static void inc_ref(object_t *obj) {
    object_dynamic_real_t *drobj = (object_dynamic_real_t *)obj;
    assert(drobj->state != ZOMBIE);
    retain_gc_ref(&drobj->refs);
}

/** @brief Implements @ref object_vtbl_t::dec_ref. */
static void dec_ref(object_t *obj) {
    object_dynamic_real_t *drobj = (object_dynamic_real_t *)obj;
    assert(drobj->state != ZOMBIE);
    if (release_gc_ref(&drobj->refs)) {
        release_or_clear(drobj);
    }
}

/** @brief Implements @ref object_vtbl_t::mark. */
static void mark(object_t *obj, object_t **pending) {
    (void)pending;
    object_dynamic_real_t *drobj = (object_dynamic_real_t *)obj;
    assert(drobj->state != ZOMBIE);
    drobj->state = MARKED;
}

/** @brief Subtracts a swept edge while a traced owner keeps the value alive. */
static void drop_marked_reference(object_t *obj) {
    object_dynamic_real_t *real = (object_dynamic_real_t *)obj;
    if (real->state == MARKED)
        drop_swept_gc_ref(&real->refs);
}

/** @brief Implements @ref object_vtbl_t::sweep. */
static bool sweep(object_t *obj) {
    object_dynamic_real_t *drobj = (object_dynamic_real_t *)obj;
    assert(drobj->state != ZOMBIE);
    if (drobj->state == UNMARKED) {
        release_or_clear(drobj);
        return true;
    } else {
        drobj->state = UNMARKED;
        return false;
    }
}

/** @brief Implements @ref object_vtbl_t::release. */
static void release(object_t *obj) {
    object_dynamic_real_t *diobj = (object_dynamic_real_t *)obj;
    if (diobj->state == ZOMBIE)
        remove_pooled_object(&obj->process->real_numbers, obj, sizeof(object_dynamic_real_t));
    else
        remove_object_from_list(&obj->process->objects, obj);
    FREE(obj);
}

/** @brief Implements @ref object_vtbl_t::clone. */
static object_t *clone(process_t *process, object_t *obj) {
    if (process == obj->process) {
        INCREF(obj);
        return obj;
    }
    return create_real_number_object(process, get_object_real_value(obj).value);
}

/** @brief Implements @ref object_vtbl_t::to_string. */
static string_value_t to_string(const object_t *obj) {
    double value = get_object_real_value(obj).value;
    return format_string(U"%f", value);
}

/** @brief Implements @ref object_vtbl_t::to_string_notation. */
static string_value_t to_string_notation(const object_t *obj) {
    return to_string(obj);
}

/** @brief Array of prototypes for the real number object. */
static object_t *prototypes[1];

/** @brief Implements @ref object_vtbl_t::get_prototypes. */
static object_array_t get_prototypes(const object_t *obj) {
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        prototypes[0] = get_real_proto();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = prototypes, .size = 1};
    return result;
}

/** @brief Implements @ref object_vtbl_t::get_topology. */
static object_array_t get_topology(const object_t *obj) {
    static object_t *topology[3] = {0};
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        topology[0] = get_real_proto();
        topology[1] = get_numeric_proto();
        topology[2] = get_root_object();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = topology, .size = 3};
    return result;
}

/** @brief Implements @ref object_vtbl_t::unary_minus. */
static operation_result_t unary_minus(process_t *process, object_t *obj) {
    return operation_success(create_real_number_object(process, -get_object_real_value(obj).value));
}

/** @brief Implements @ref object_vtbl_t::increment. */
static operation_result_t increment(process_t *process, object_t *obj) {
    return operation_success(
        create_real_number_object(process, get_object_real_value(obj).value + 1.0));
}

/** @brief Implements @ref object_vtbl_t::decrement. */
static operation_result_t decrement(process_t *process, object_t *obj) {
    return operation_success(
        create_real_number_object(process, get_object_real_value(obj).value - 1.0));
}

/** @brief Implements @ref object_vtbl_t::add. */
static operation_result_t add(process_t *process, object_t *obj1, object_t *obj2) {
    real_value_t first = get_object_real_value(obj1);
    real_value_t second = get_object_real_value(obj2);
    if (!second.has_value) {
        return operation_exception(get_exception_invalid_argument());
    }
    return operation_success(create_real_number_object(process, first.value + second.value));
}

/** @brief Implements @ref object_vtbl_t::subtract. */
static operation_result_t subtract(process_t *process, object_t *obj1, object_t *obj2) {
    real_value_t first = get_object_real_value(obj1);
    real_value_t second = get_object_real_value(obj2);
    if (!second.has_value) {
        return operation_exception(get_exception_invalid_argument());
    }
    return operation_success(create_real_number_object(process, first.value - second.value));
}

/** @brief Implements @ref object_vtbl_t::multiply. */
static operation_result_t multiply(process_t *process, object_t *obj1, object_t *obj2) {
    real_value_t first = get_object_real_value(obj1);
    real_value_t second = get_object_real_value(obj2);
    if (!second.has_value) {
        return operation_exception(get_exception_invalid_argument());
    }
    return operation_success(create_real_number_object(process, first.value * second.value));
}

/** @brief Implements @ref object_vtbl_t::divide. */
static operation_result_t divide(process_t *process, object_t *obj1, object_t *obj2) {
    real_value_t first = get_object_real_value(obj1);
    real_value_t second = get_object_real_value(obj2);
    if (!second.has_value) {
        return operation_exception(get_exception_invalid_argument());
    }
    if (second.value == 0) {
        return operation_exception(get_exception_division_by_zero());
    }
    return operation_success(create_real_number_object(process, first.value / second.value));
}

/** @brief Implements @ref object_vtbl_t::power. */
static operation_result_t power(process_t *process, object_t *obj1, object_t *obj2) {
    real_value_t first = get_object_real_value(obj1);
    real_value_t second = get_object_real_value(obj2);
    if (!second.has_value) {
        return operation_exception(get_exception_invalid_argument());
    }
    return operation_success(create_real_number_object(process, pow(first.value, second.value)));
}

/** @brief Implements @ref object_vtbl_t::get_boolean_value. */
static bool get_boolean_value(const object_t *obj) {
    return get_object_real_value(obj).value != 0.0;
}

/** @brief Implements @ref object_vtbl_t::get_integer_value. */
static int_value_t static_get_integer_value(const object_t *obj) {
    return (int_value_t){false, 0};
}

/** @brief Implements @ref object_vtbl_t::get_integer_value. */
static int_value_t dynamic_get_integer_value(const object_t *obj) {
    object_dynamic_real_t *drobj = (object_dynamic_real_t *)obj;
    double value = drobj->value;
    if (value == trunc(value) && value >= (double)INT64_MIN && value <= (double)INT64_MAX) {
        return (int_value_t){true, (int64_t)value};
    }
    return (int_value_t){false, 0};
}

/** @brief Implements @ref object_vtbl_t::get_real_value. */
static real_value_t static_get_real_value(const object_t *obj) {
    object_static_real_t *srobj = (object_static_real_t *)obj;
    return (real_value_t){true, srobj->value};
}

/** @brief Implements @ref object_vtbl_t::get_real_value. */
static real_value_t dynamic_get_real_value(const object_t *obj) {
    object_dynamic_real_t *drobj = (object_dynamic_real_t *)obj;
    return (real_value_t){true, drobj->value};
}

/** @brief This virtual table defines the behavior of the static real number object. */
static object_vtbl_t static_vtbl = {.type = TYPE_NUMBER,
                                    .inc_ref = stub_memory_function,
                                    .dec_ref = stub_memory_function,
                                    .sweep = no_sweep,
                                    .release = stub_memory_function,
                                    .compare = compare_numeric_keys,
                                    .clone = clone,
                                    .to_string = to_string,
                                    .to_string_notation = to_string_notation,
                                    .get_prototypes = get_prototypes,
                                    .get_topology = get_topology,
                                    .get_keys = no_object_keys,
                                    .get_property = no_object_property,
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
                                    .unary_plus = numeric_unary_plus,
                                    .unary_minus = unary_minus,
                                    .increment = increment,
                                    .decrement = decrement,
                                    .add = add,
                                    .subtract = subtract,
                                    .multiply = multiply,
                                    .divide = divide,
                                    .modulo = stub_modulo,
                                    .power = power,
                                    .less = common_less,
                                    .less_or_equal = common_less_or_equal,
                                    .greater = common_greater,
                                    .greater_or_equal = common_greater_or_equal,
                                    .equal = common_equal,
                                    .not_equal = common_not_equal,
                                    .get_boolean_value = get_boolean_value,
                                    .get_integer_value = static_get_integer_value,
                                    .get_real_value = static_get_real_value,
                                    .call = stub_call};

/** @brief Static real number object representing the mathematical constant π (Pi). */
static object_static_real_t pi_object = {.base = {.vtbl = &static_vtbl}, .value = M_PI};

object_t *get_pi_object(void) {
    return &pi_object.base;
}

/** @brief This virtual table defines the behavior of the dynamic real number object. */
/** @brief Direct dynamically owned payload in this part of the managed heap. */
static size_t gc_owned_payload(const object_t *obj) {
    (void)obj;
    return sizeof(object_dynamic_real_t);
}

static object_vtbl_t dynamic_vtbl = {.type = TYPE_NUMBER,
                                     .inc_ref = inc_ref,
                                     .dec_ref = dec_ref,
                                     .gc_owned_payload = gc_owned_payload,
                                     .mark = mark,
                                     .sweep = sweep,
                                     .drop_swept_reference = drop_marked_reference,
                                     .release = release,
                                     .compare = compare_numeric_keys,
                                     .clone = clone,
                                     .to_string = to_string,
                                     .to_string_notation = to_string_notation,
                                     .get_prototypes = get_prototypes,
                                     .get_topology = get_topology,
                                     .get_keys = no_object_keys,
                                     .get_property = no_object_property,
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
                                     .unary_plus = numeric_unary_plus,
                                     .unary_minus = unary_minus,
                                     .increment = increment,
                                     .decrement = decrement,
                                     .add = add,
                                     .subtract = subtract,
                                     .multiply = multiply,
                                     .divide = divide,
                                     .modulo = stub_modulo,
                                     .power = power,
                                     .less = common_less,
                                     .less_or_equal = common_less_or_equal,
                                     .greater = common_greater,
                                     .greater_or_equal = common_greater_or_equal,
                                     .equal = common_equal,
                                     .not_equal = common_not_equal,
                                     .get_boolean_value = get_boolean_value,
                                     .get_integer_value = dynamic_get_integer_value,
                                     .get_real_value = dynamic_get_real_value,
                                     .call = stub_call};

object_t *create_real_number_object(process_t *process, double value) {
    object_dynamic_real_t *obj;
    if (process->real_numbers.size > 0) {
        obj = (object_dynamic_real_t *)process->real_numbers.head;
        remove_pooled_object(&process->real_numbers, &obj->base, sizeof(*obj));
    } else {
        obj = (object_dynamic_real_t *)CALLOC(sizeof(object_dynamic_real_t));
        obj->base.vtbl = &dynamic_vtbl;
        obj->base.process = process;
    }
    obj->refs = 1;
    obj->state = UNMARKED;
    obj->value = value;
    add_object_to_list(&process->objects, &obj->base);
    return &obj->base;
}

bool is_real_object(const object_t *obj) {
    return obj->vtbl == &static_vtbl || obj->vtbl == &dynamic_vtbl;
}
