/** @file addition.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Abstract normal results of left-dispatched addition.
 */
#include "addition.h"

#include "lib/memory/allocate.h"
#include "lib/numbers/integer_math.h"
#include "lib/strings/string_ext.h"

/** @brief Calculates integer constant plus integer constant. */
static const lattice_element_t *add_integer_constants(arena_t *arena,
                                                      const lattice_element_t *left,
                                                      const lattice_element_t *right) {
    const integer_constant_element_t *left_int = (const integer_constant_element_t *)left;
    const integer_constant_element_t *right_int = (const integer_constant_element_t *)right;
    return make_integer_constant_element(arena,
                                         add_int64_saturating(left_int->value, right_int->value));
}

/** @brief Calculates integer range plus integer constant. */
static const lattice_element_t *add_integer_range_and_constant(arena_t *arena,
                                                               const lattice_element_t *range,
                                                               const lattice_element_t *constant) {
    const integer_range_element_t *int_range = (const integer_range_element_t *)range;
    const integer_constant_element_t *int_constant = (const integer_constant_element_t *)constant;
    int64_t min;
    int64_t max;
    min = add_int64_saturating(int_range->min, int_constant->value);
    max = add_int64_saturating(int_range->max, int_constant->value);
    return make_integer_range_element(arena, min, max);
}

/** @brief Calculates integer range plus integer range. */
static const lattice_element_t *
add_integer_ranges(arena_t *arena, const lattice_element_t *left, const lattice_element_t *right) {
    const integer_range_element_t *left_range = (const integer_range_element_t *)left;
    const integer_range_element_t *right_range = (const integer_range_element_t *)right;
    int64_t min;
    int64_t max;
    min = add_int64_saturating(left_range->min, right_range->min);
    max = add_int64_saturating(left_range->max, right_range->max);
    return make_integer_range_element(arena, min, max);
}

/** @brief Calculates string constant plus string constant. */
static const lattice_element_t *add_string_constants(arena_t *arena,
                                                     const lattice_element_t *left,
                                                     const lattice_element_t *right) {
    const string_constant_element_t *left_string = (const string_constant_element_t *)left;
    const string_constant_element_t *right_string = (const string_constant_element_t *)right;

    if (left_string->value.length == 0) {
        return right;
    }
    if (right_string->value.length == 0) {
        return left;
    }
    size_t length = left_string->value.length + right_string->value.length;
    gchar_t *data = (gchar_t *)alloc_from_arena(arena, sizeof(gchar_t) * length);
    MEMCPY(data, left_string->value.data, left_string->value.length);
    MEMCPY(data + left_string->value.length, right_string->value.data, right_string->value.length);
    return make_string_constant_element(arena, (string_view_t){.data = data, .length = length});
}

/** @brief Calculates the abstract result of integer-like addition. */
static const lattice_element_t *calculate_integer_addition(arena_t *arena,
                                                           const lattice_element_t *left,
                                                           const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
            return make_numeric_element();

        case LATTICE_INTEGER:
            return make_integer_element();

        case LATTICE_INTEGER_CONSTANT:
            switch (left->type) {
                case LATTICE_INTEGER_CONSTANT:
                    return add_integer_constants(arena, left, right);
                case LATTICE_INTEGER_RANGE:
                    return add_integer_range_and_constant(arena, left, right);
                case LATTICE_INTEGER:
                    return make_integer_element();
                default:
                    return make_bottom_element();
            }

        case LATTICE_INTEGER_RANGE:
            switch (left->type) {
                case LATTICE_INTEGER_CONSTANT:
                    return add_integer_range_and_constant(arena, right, left);
                case LATTICE_INTEGER_RANGE:
                    return add_integer_ranges(arena, left, right);
                case LATTICE_INTEGER:
                    return make_integer_element();
                default:
                    return make_bottom_element();
            }

        case LATTICE_REAL:
            return make_real_element();

        case LATTICE_REAL_CONSTANT:
            if (left->type == LATTICE_INTEGER_CONSTANT) {
                const integer_constant_element_t *int_constant =
                    (const integer_constant_element_t *)left;
                const real_constant_element_t *real_constant =
                    (const real_constant_element_t *)right;

                return make_real_constant_element(arena,
                                                  integer_to_double(int_constant->value)
                                                      + real_constant->value);
            }
            return make_real_element();

        default:
            /* Incompatible operand: no normal result (BOTTOM). */
            return make_bottom_element();
    }
}

/** @brief Calculates the abstract result of real-like addition. */
static const lattice_element_t *calculate_real_addition(arena_t *arena,
                                                        const lattice_element_t *left,
                                                        const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_REAL:
            return make_real_element();

        case LATTICE_INTEGER_CONSTANT:
            if (left->type == LATTICE_REAL_CONSTANT) {
                const real_constant_element_t *real_constant =
                    (const real_constant_element_t *)left;
                const integer_constant_element_t *int_constant =
                    (const integer_constant_element_t *)right;

                return make_real_constant_element(arena,
                                                  real_constant->value
                                                      + integer_to_double(int_constant->value));
            }
            return make_real_element();

        case LATTICE_REAL_CONSTANT:
            if (left->type == LATTICE_REAL_CONSTANT) {
                const real_constant_element_t *left_value = (const real_constant_element_t *)left;
                const real_constant_element_t *right_value = (const real_constant_element_t *)right;

                return make_real_constant_element(arena, left_value->value + right_value->value);
            }
            return make_real_element();

        default:
            /* Incompatible operand: no normal result (BOTTOM). */
            return make_bottom_element();
    }
}

/** @brief Calculates the abstract result of broad numeric addition. */
static const lattice_element_t *calculate_numeric_addition(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
            return make_numeric_element();

        default:
            /* Incompatible operand: no normal result (BOTTOM). */
            return make_bottom_element();
    }
}

/** @brief Calculates the abstract result of string concatenation. */
static const lattice_element_t *calculate_string_addition(arena_t *arena,
                                                          const lattice_element_t *left,
                                                          const lattice_element_t *right) {
    if (left->type != LATTICE_STRING_CONSTANT)
        return make_string_element();
    if (right->type == LATTICE_STRING_CONSTANT)
        return add_string_constants(arena, left, right);
    string_value_t text;
    switch (right->type) {
        case LATTICE_NULL:
            text = format_string(U"null");
            break;
        case LATTICE_TRUE:
            text = format_string(U"true");
            break;
        case LATTICE_FALSE:
            text = format_string(U"false");
            break;
        case LATTICE_INTEGER_CONSTANT:
            text = format_string(U"%ld", ((const integer_constant_element_t *)right)->value);
            break;
        case LATTICE_REAL_CONSTANT:
            text = format_string(U"%f", ((const real_constant_element_t *)right)->value);
            break;
        default:
            return make_string_element();
    }
    /* Copy even for an empty left operand: text is temporary storage. */
    const string_constant_element_t *str = (const string_constant_element_t *)left;
    size_t length = str->value.length + text.length;
    gchar_t *data = alloc_from_arena(arena, (length + 1) * sizeof(gchar_t));
    MEMCPY(data, str->value.data, str->value.length);
    MEMCPY(data + str->value.length, text.data, text.length);
    data[length] = 0;
    FREE_STRING(text);
    return make_string_constant_element(arena, (string_view_t){data, length});
}

/** @brief Converts a character code to an arena-allocated string view. */
static string_view_t char_to_string_view(arena_t *arena, uint32_t value) {
    if (sizeof(gchar_t) > 2 || value < 0x10000) {
        gchar_t *data = alloc_from_arena(arena, 2 * sizeof(gchar_t));
        data[0] = (gchar_t)value;
        data[1] = 0;
        return (string_view_t){data, 1};
    }
    value -= 0x10000;
    gchar_t *data = alloc_from_arena(arena, 3 * sizeof(gchar_t));
    data[0] = (gchar_t)(0xD800 + (value >> 10));
    data[1] = (gchar_t)(0xDC00 + (value & 0x3FF));
    data[2] = 0;
    return (string_view_t){data, 2};
}

/** @brief Concatenates a character constant with a string view. */
static const lattice_element_t *
append_char_and_text(arena_t *arena, string_view_t left_text, string_view_t right_text) {
    size_t length = left_text.length + right_text.length;
    gchar_t *data = alloc_from_arena(arena, sizeof(gchar_t) * length);
    MEMCPY(data, left_text.data, left_text.length);
    MEMCPY(data + left_text.length, right_text.data, right_text.length);
    return make_string_constant_element(arena, (string_view_t){.data = data, .length = length});
}

/** @brief Calculates the abstract result of character concatenation. */
static const lattice_element_t *calculate_char_addition(arena_t *arena,
                                                        const lattice_element_t *left,
                                                        const lattice_element_t *right) {
    const char_constant_element_t *left_char = (const char_constant_element_t *)left;
    if (right->type == LATTICE_STRING_CONSTANT) {
        return append_char_and_text(arena,
                                    char_to_string_view(arena, left_char->value),
                                    ((const string_constant_element_t *)right)->value);
    }
    if (right->type == LATTICE_CHAR_CONSTANT) {
        const char_constant_element_t *right_char = (const char_constant_element_t *)right;
        return append_char_and_text(arena,
                                    char_to_string_view(arena, left_char->value),
                                    char_to_string_view(arena, right_char->value));
    }
    if (right->type == LATTICE_INTEGER_CONSTANT) {
        string_value_t right_text =
            format_string(U"%ld", ((const integer_constant_element_t *)right)->value);
        const lattice_element_t *result =
            append_char_and_text(arena,
                                 char_to_string_view(arena, left_char->value),
                                 (string_view_t){right_text.data, right_text.length});
        FREE_STRING(right_text);
        return result;
    }
    return make_string_element();
}

const lattice_element_t *
lattice_add(arena_t *arena, const lattice_element_t *left, const lattice_element_t *right) {
    right = lattice_widen_nullable(right);
    if (left->type == LATTICE_BOTTOM || right->type == LATTICE_BOTTOM)
        return make_bottom_element();
    if (lattice_may_dispatch_operator(left))
        return make_top_element();
    switch (left->type) {
        case LATTICE_BOTTOM:
            return make_bottom_element();

        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
            /* A string on the left can concatenate any existing value. */
            return make_top_element();

        case LATTICE_NULL:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            /* Incompatible operand: no normal result (BOTTOM). */
            return make_bottom_element();

        case LATTICE_NUMERIC:
            return calculate_numeric_addition(right);

        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
            return calculate_integer_addition(arena, left, right);

        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
            return calculate_real_addition(arena, left, right);

        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
            return calculate_string_addition(arena, left, right);

        case LATTICE_CHAR:
            return make_string_element();

        case LATTICE_CHAR_CONSTANT:
            return calculate_char_addition(arena, left, right);

        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
            /* Array models are not implemented yet. */
            return make_top_element();

        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_bottom_element();
    }

    return make_bottom_element();
}
