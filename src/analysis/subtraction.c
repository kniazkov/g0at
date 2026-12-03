/** @file subtraction.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Normal-result domains for numeric subtraction.
 */
#include "subtraction.h"

#include "lib/numbers/integer_math.h"

static bool is_constant(const lattice_element_t *value) {
    return value->type == LATTICE_INTEGER_CONSTANT || value->type == LATTICE_REAL_CONSTANT;
}

static double constant_real(const lattice_element_t *value) {
    return value->type == LATTICE_INTEGER_CONSTANT
               ? integer_to_double(((const integer_constant_element_t *)value)->value)
               : ((const real_constant_element_t *)value)->value;
}

/** @brief Treats integer constants as singleton intervals. */
static void bounds(const lattice_element_t *value, int64_t *min, int64_t *max) {
    if (value->type == LATTICE_INTEGER_CONSTANT) {
        *min = *max = ((const integer_constant_element_t *)value)->value;
    } else {
        *min = ((const integer_range_element_t *)value)->min;
        *max = ((const integer_range_element_t *)value)->max;
    }
}

const lattice_element_t *
lattice_subtract(arena_t *arena, const lattice_element_t *left, const lattice_element_t *right) {
    right = lattice_widen_nullable(right);
    if (left->type == LATTICE_BOTTOM || right->type == LATTICE_BOTTOM)
        return make_bottom_element();
    if (lattice_may_dispatch_operator(left))
        return make_top_element();
    /* Future array models cannot yet constrain the builtin result. */
    if (is_array_lattice_element(left))
        return make_top_element();
    if (!is_numeric_lattice_element(left))
        return make_bottom_element();
    if (right->type == LATTICE_TOP || right->type == LATTICE_NOT_NULL)
        return is_real_lattice_element(left) ? make_real_element() : make_numeric_element();
    if (!is_numeric_lattice_element(right))
        return make_bottom_element();
    if (left->type == LATTICE_INTEGER_CONSTANT && right->type == LATTICE_INTEGER_CONSTANT)
        return make_integer_constant_element(
            arena,
            subtract_int64_saturating(((const integer_constant_element_t *)left)->value,
                                      ((const integer_constant_element_t *)right)->value));
    if (is_constant(left) && is_constant(right))
        return make_real_constant_element(arena, constant_real(left) - constant_real(right));
    if (is_real_lattice_element(left) || is_real_lattice_element(right))
        return make_real_element();
    if (left->type == LATTICE_NUMERIC || right->type == LATTICE_NUMERIC)
        return make_numeric_element();
    if (left->type == LATTICE_INTEGER || right->type == LATTICE_INTEGER)
        return make_integer_element();
    int64_t left_min, left_max, right_min, right_max, min, max;
    bounds(left, &left_min, &left_max);
    bounds(right, &right_min, &right_max);
    min = subtract_int64_saturating(left_min, right_max);
    max = subtract_int64_saturating(left_max, right_min);
    return make_integer_range_element(arena, min, max);
}
