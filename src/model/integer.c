/**
 * @file integer.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementations of an object representing an integer.
 */

#include "common_methods.h"
#include "gc_refcount.h"
#include "lib/memory/allocate.h"
#include "lib/numbers/bitwise.h"
#include "lib/numbers/integer_math.h"
#include "lib/strings/string_ext.h"
#include "object.h"
#include "object_state.h"
#include "process.h"

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>

/** @brief A static integer object. */
typedef struct {
    object_t base; ///< The base object that provides common functionality.
    int64_t value; ///< The integer value of the object.
} object_static_integer_t;

/** @brief A dynamic integer object. */
typedef struct {
    object_t base;        ///< The base object that provides common functionality.
    gc_refcount_t refs;   ///< Reference count.
    object_state_t state; ///< The state of the object (e.g., unmarked, marked, or zombie).
    int64_t value;        ///< The integer value of the object.
} object_dynamic_integer_t;

/** @brief Releases or clears a dynamic integer object. */
static void release_or_clear(object_dynamic_integer_t *diobj) {
    remove_object_from_list(&diobj->base.process->objects, &diobj->base);
    if (!try_pool_object(&diobj->base.process->integers, &diobj->base, sizeof(*diobj))) {
        FREE(diobj);
    } else {
        diobj->refs = 0;
        diobj->state = ZOMBIE;
        diobj->value = 0;
    }
}

/** @brief Implements @ref object_vtbl_t::inc_ref. */
static void inc_ref(object_t *obj) {
    object_dynamic_integer_t *diobj = (object_dynamic_integer_t *)obj;
    assert(diobj->state != ZOMBIE);
    retain_gc_ref(&diobj->refs);
}

/** @brief Implements @ref object_vtbl_t::dec_ref. */
static void dec_ref(object_t *obj) {
    object_dynamic_integer_t *diobj = (object_dynamic_integer_t *)obj;
    assert(diobj->state != ZOMBIE);
    if (release_gc_ref(&diobj->refs)) {
        release_or_clear(diobj);
    }
}

/** @brief Implements @ref object_vtbl_t::mark. */
static void mark(object_t *obj, object_t **pending) {
    (void)pending;
    object_dynamic_integer_t *diobj = (object_dynamic_integer_t *)obj;
    assert(diobj->state != ZOMBIE);
    diobj->state = MARKED;
}

/** @brief Subtracts a swept edge while a traced owner keeps the value alive. */
static void drop_marked_reference(object_t *obj) {
    object_dynamic_integer_t *integer = (object_dynamic_integer_t *)obj;
    if (integer->state == MARKED)
        drop_swept_gc_ref(&integer->refs);
}

/** @brief Implements @ref object_vtbl_t::sweep. */
static bool sweep(object_t *obj) {
    object_dynamic_integer_t *diobj = (object_dynamic_integer_t *)obj;
    assert(diobj->state != ZOMBIE);
    if (diobj->state == UNMARKED) {
        release_or_clear(diobj);
        return true;
    } else {
        diobj->state = UNMARKED;
        return false;
    }
}

/** @brief Implements @ref object_vtbl_t::release. */
static void release(object_t *obj) {
    object_dynamic_integer_t *diobj = (object_dynamic_integer_t *)obj;
    if (diobj->state == ZOMBIE)
        remove_pooled_object(&obj->process->integers, obj, sizeof(object_dynamic_integer_t));
    else
        remove_object_from_list(&obj->process->objects, obj);
    FREE(obj);
}

static operation_result_t bitwise_not(process_t *process, object_t *obj) {
    return operation_success(
        create_integer_object(process, invert_integer(get_object_integer_value(obj).value)));
}

static operation_result_t
bitwise_binary(process_t *process, object_t *left, object_t *right, bitwise_kind_t kind) {
    if (!is_integer_object(right))
        return operation_exception(get_exception_invalid_argument());
    int64_t a = get_object_integer_value(left).value, b = get_object_integer_value(right).value;
    if ((kind == BIT_SHIFT_LEFT || kind == BIT_SHIFT_RIGHT) && (b < 0 || b > 63))
        return operation_exception(get_exception_invalid_argument());
    return operation_success(create_integer_object(process, bitwise_integer(a, b, kind)));
}

static operation_result_t bitwise_and(process_t *process, object_t *left, object_t *right) {
    return bitwise_binary(process, left, right, BIT_AND);
}

static operation_result_t bitwise_or(process_t *process, object_t *left, object_t *right) {
    return bitwise_binary(process, left, right, BIT_OR);
}

static operation_result_t bitwise_xor(process_t *process, object_t *left, object_t *right) {
    return bitwise_binary(process, left, right, BIT_XOR);
}

static operation_result_t shift_left(process_t *process, object_t *left, object_t *right) {
    return bitwise_binary(process, left, right, BIT_SHIFT_LEFT);
}

static operation_result_t shift_right(process_t *process, object_t *left, object_t *right) {
    return bitwise_binary(process, left, right, BIT_SHIFT_RIGHT);
}

/** @brief Implements @ref object_vtbl_t::clone. */
static object_t *clone(process_t *process, object_t *obj) {
    if (process == obj->process) {
        INCREF(obj);
        return obj;
    }
    return create_integer_object(process, get_object_integer_value(obj).value);
}

/** @brief Implements @ref object_vtbl_t::to_string. */
static string_value_t to_string(const object_t *obj) {
    int64_t value = get_object_integer_value(obj).value;
    return format_string(U"%ld", value);
}

/** @brief Implements @ref object_vtbl_t::to_string_notation. */
static string_value_t to_string_notation(const object_t *obj) {
    return to_string(obj);
}

/** @brief Array of prototypes for the integer object. */
static object_t *prototypes[1];

/** @brief Implements @ref object_vtbl_t::get_prototypes. */
static object_array_t get_prototypes(const object_t *obj) {
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        prototypes[0] = get_integer_proto();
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
        topology[0] = get_integer_proto();
        topology[1] = get_numeric_proto();
        topology[2] = get_root_object();
        finish_static_publication(&ready);
    }
    object_array_t result = {.items = topology, .size = 3};
    return result;
}

/** @brief Implements @ref object_vtbl_t::unary_minus. */
static operation_result_t unary_minus(process_t *process, object_t *obj) {
    return operation_success(
        create_integer_object(process,
                              subtract_int64_saturating(0, get_object_integer_value(obj).value)));
}

/** @brief Implements @ref object_vtbl_t::increment. */
static operation_result_t increment(process_t *process, object_t *obj) {
    return operation_success(
        create_integer_object(process,
                              add_int64_saturating(get_object_integer_value(obj).value, 1)));
}

/** @brief Implements @ref object_vtbl_t::decrement. */
static operation_result_t decrement(process_t *process, object_t *obj) {
    return operation_success(
        create_integer_object(process,
                              subtract_int64_saturating(get_object_integer_value(obj).value, 1)));
}

/** @brief Implements @ref object_vtbl_t::add. */
static operation_result_t add(process_t *process, object_t *obj1, object_t *obj2) {
    int_value_t first = get_object_integer_value(obj1);
    if (is_integer_object(obj2)) {
        int_value_t second_int = get_object_integer_value(obj2);
        return operation_success(
            create_integer_object(process, add_int64_saturating(first.value, second_int.value)));
    }
    real_value_t second_real = get_object_real_value(obj2);
    if (second_real.has_value) {
        return operation_success(
            create_real_number_object(process, integer_to_double(first.value) + second_real.value));
    }
    return operation_exception(get_exception_invalid_argument());
}

/** @brief Implements @ref object_vtbl_t::subtract. */
static operation_result_t subtract(process_t *process, object_t *obj1, object_t *obj2) {
    int_value_t first = get_object_integer_value(obj1);
    if (is_integer_object(obj2)) {
        int_value_t second_int = get_object_integer_value(obj2);
        return operation_success(
            create_integer_object(process,
                                  subtract_int64_saturating(first.value, second_int.value)));
    }
    real_value_t second_real = get_object_real_value(obj2);
    if (second_real.has_value) {
        return operation_success(
            create_real_number_object(process, integer_to_double(first.value) - second_real.value));
    }
    return operation_exception(get_exception_invalid_argument());
}

/** @brief Implements @ref object_vtbl_t::multiply. */
static operation_result_t multiply(process_t *process, object_t *obj1, object_t *obj2) {
    int_value_t first = get_object_integer_value(obj1);
    if (is_integer_object(obj2)) {
        int_value_t second_int = get_object_integer_value(obj2);
        return operation_success(
            create_integer_object(process,
                                  multiply_int64_saturating(first.value, second_int.value)));
    }
    real_value_t second_real = get_object_real_value(obj2);
    if (second_real.has_value) {
        return operation_success(
            create_real_number_object(process, integer_to_double(first.value) * second_real.value));
    }
    return operation_exception(get_exception_invalid_argument());
}

/** @brief Implements @ref object_vtbl_t::divide. */
static operation_result_t divide(process_t *process, object_t *obj1, object_t *obj2) {
    int64_t first = get_object_integer_value(obj1).value;
    if (is_integer_object(obj2)) {
        int64_t second = get_object_integer_value(obj2).value;
        if (second == 0)
            return operation_exception(get_exception_division_by_zero());
        /* Neither / nor % is defined for this pair in C. */
        if (first == INT64_MIN && second == -1)
            return operation_success(create_integer_object(process, INT64_MAX));
        if (first % second == 0)
            return operation_success(create_integer_object(process, first / second));
        return operation_success(
            create_real_number_object(process,
                                      integer_to_double(first) / integer_to_double(second)));
    }
    real_value_t second = get_object_real_value(obj2);
    if (!second.has_value)
        return operation_exception(get_exception_invalid_argument());
    if (second.value == 0)
        return operation_exception(get_exception_division_by_zero());
    return operation_success(
        create_real_number_object(process, integer_to_double(first) / second.value));
}

/** @brief Implements @ref object_vtbl_t::modulo. */
static operation_result_t modulo(process_t *process, object_t *obj1, object_t *obj2) {
    int_value_t first = get_object_integer_value(obj1);
    if (is_integer_object(obj2)) {
        int_value_t second_int = get_object_integer_value(obj2);
        if (second_int.value == 0)
            return operation_exception(get_exception_division_by_zero());
        if (first.value == INT64_MIN && second_int.value == -1)
            return operation_success(get_integer_zero());
        return operation_success(create_integer_object(process, first.value % second_int.value));
    }
    return operation_exception(get_exception_invalid_argument());
}

/** @brief Implements @ref object_vtbl_t::power. */
static operation_result_t power(process_t *process, object_t *obj1, object_t *obj2) {
    int_value_t first = get_object_integer_value(obj1);
    real_value_t second = get_object_real_value(obj2);
    if (second.has_value) {
        return operation_success(
            create_real_number_object(process, pow(integer_to_double(first.value), second.value)));
    }
    return operation_exception(get_exception_invalid_argument());
}

/** @brief Implements @ref object_vtbl_t::get_boolean_value. */
static bool get_boolean_value(const object_t *obj) {
    return get_object_integer_value(obj).value != 0;
}

/** @brief Implements @ref object_vtbl_t::get_integer_value. */
static int_value_t static_get_integer_value(const object_t *obj) {
    object_static_integer_t *siobj = (object_static_integer_t *)obj;
    return (int_value_t){true, siobj->value};
}

/** @brief Implements @ref object_vtbl_t::get_integer_value. */
static int_value_t dynamic_get_integer_value(const object_t *obj) {
    object_dynamic_integer_t *diobj = (object_dynamic_integer_t *)obj;
    return (int_value_t){true, diobj->value};
}

/** @brief Implements @ref object_vtbl_t::get_real_value. */
static real_value_t static_get_real_value(const object_t *obj) {
    object_static_integer_t *siobj = (object_static_integer_t *)obj;
    return (real_value_t){true, (double)siobj->value};
}

/** @brief Implements @ref object_vtbl_t::get_real_value. */
static real_value_t dynamic_get_real_value(const object_t *obj) {
    object_dynamic_integer_t *diobj = (object_dynamic_integer_t *)obj;
    return (real_value_t){true, (double)diobj->value};
}

/** @brief This virtual table defines the behavior of the static integer object. */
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
                                    .bitwise_not = bitwise_not,
                                    .bitwise_and = bitwise_and,
                                    .bitwise_or = bitwise_or,
                                    .bitwise_xor = bitwise_xor,
                                    .shift_left = shift_left,
                                    .shift_right = shift_right,
                                    .unary_plus = numeric_unary_plus,
                                    .unary_minus = unary_minus,
                                    .increment = increment,
                                    .decrement = decrement,
                                    .add = add,
                                    .subtract = subtract,
                                    .multiply = multiply,
                                    .divide = divide,
                                    .modulo = modulo,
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

/** @brief The total number of static integer objects. */
#define STATIC_INTEGER_RANGE (MAX_STATIC_INTEGER - MIN_STATIC_INTEGER + 1)

/** @brief Static array of objects representing static integer values. */
static object_static_integer_t static_integers[STATIC_INTEGER_RANGE];

/** @brief Initializes the static integer objects array. */
static void initialize_static_integers() {
    for (int i = MIN_STATIC_INTEGER; i <= MAX_STATIC_INTEGER; ++i) {
        static_integers[i - MIN_STATIC_INTEGER] =
            (object_static_integer_t){{&static_vtbl, NULL, NULL, NULL}, i};
    }
}

object_t *get_static_integer_object(int value) {
    assert(value >= MIN_STATIC_INTEGER && value <= MAX_STATIC_INTEGER);
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        initialize_static_integers();
        finish_static_publication(&ready);
    }
    return &static_integers[value - MIN_STATIC_INTEGER].base;
}

object_t *get_exit_code_object(uint8_t value) {
    /* Keep the ordinary integer cache/pool policy unchanged. The unsigned
       exit-code extension is only used for immutable completion properties. */
    if (value <= MAX_STATIC_INTEGER)
        return get_static_integer_object(value);
    static object_static_integer_t high_codes[UINT8_MAX - MAX_STATIC_INTEGER];
    static static_publication_t ready;
    if (claim_static_publication(&ready)) {
        for (int i = MAX_STATIC_INTEGER + 1; i <= UINT8_MAX; ++i)
            high_codes[i - MAX_STATIC_INTEGER - 1] =
                (object_static_integer_t){{&static_vtbl, NULL, NULL, NULL}, i};
        finish_static_publication(&ready);
    }
    return &high_codes[value - MAX_STATIC_INTEGER - 1].base;
}

object_t *get_integer_zero() {
    return get_static_integer_object(0);
}

/** @brief This virtual table defines the behavior of the dynamic integer object. */
/** @brief Direct dynamically owned payload in this part of the managed heap. */
static size_t gc_owned_payload(const object_t *obj) {
    (void)obj;
    return sizeof(object_dynamic_integer_t);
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
                                     .bitwise_not = bitwise_not,
                                     .bitwise_and = bitwise_and,
                                     .bitwise_or = bitwise_or,
                                     .bitwise_xor = bitwise_xor,
                                     .shift_left = shift_left,
                                     .shift_right = shift_right,
                                     .unary_plus = numeric_unary_plus,
                                     .unary_minus = unary_minus,
                                     .increment = increment,
                                     .decrement = decrement,
                                     .add = add,
                                     .subtract = subtract,
                                     .multiply = multiply,
                                     .divide = divide,
                                     .modulo = modulo,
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

object_t *create_integer_object(process_t *process, int64_t value) {
    if (value >= MIN_STATIC_INTEGER && value <= MAX_STATIC_INTEGER) {
        return get_static_integer_object((int)value);
    }
    object_dynamic_integer_t *obj;
    if (process->integers.size > 0) {
        obj = (object_dynamic_integer_t *)process->integers.head;
        remove_pooled_object(&process->integers, &obj->base, sizeof(*obj));
    } else {
        obj = (object_dynamic_integer_t *)CALLOC(sizeof(object_dynamic_integer_t));
        obj->base.vtbl = &dynamic_vtbl;
        obj->base.process = process;
    }
    obj->refs = 1;
    obj->state = UNMARKED;
    obj->value = value;
    add_object_to_list(&process->objects, &obj->base);
    return &obj->base;
}

/** @brief Identifies native integer representations, without numeric conversion. */
bool is_integer_object(const object_t *obj) {
    return obj->vtbl == &static_vtbl || obj->vtbl == &dynamic_vtbl;
}
