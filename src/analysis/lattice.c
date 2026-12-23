/**
 * @file lattice.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Implementation of the abstract-value lattice.
 */

#include "lattice.h"

#include "function_targets.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"

#include <assert.h>
#include <goat/integer_range.h>
#include <math.h>
#include <string.h>

/** @brief Top lattice element singleton. */
static const lattice_element_t top_element = {.type = LATTICE_TOP};

/** @brief Not-null lattice element singleton. */
static const lattice_element_t not_null_element = {.type = LATTICE_NOT_NULL};

/** @brief Null lattice element singleton. */
static const lattice_element_t null_element = {.type = LATTICE_NULL};

/** @brief Numeric lattice element singleton. */
static const lattice_element_t numeric_element = {.type = LATTICE_NUMERIC};

/** @brief Integer lattice element singleton. */
static const lattice_element_t integer_element = {.type = LATTICE_INTEGER};

/** @brief Real lattice element singleton. */
static const lattice_element_t real_element = {.type = LATTICE_REAL};

/** @brief String lattice element singleton. */
static const lattice_element_t string_element = {.type = LATTICE_STRING};

/** @brief Character lattice element singleton. */
static const lattice_element_t char_element = {.type = LATTICE_CHAR};

/** @brief Boolean lattice element singleton. */
static const lattice_element_t boolean_element = {.type = LATTICE_BOOLEAN};

/** Canonical signature keys own no arena payload and have process-long lifetime. */
static const nullable_element_t nullable_integer = {{LATTICE_NULLABLE}, &integer_element};
static const nullable_element_t nullable_real = {{LATTICE_NULLABLE}, &real_element};
static const nullable_element_t nullable_numeric = {{LATTICE_NULLABLE}, &numeric_element};
static const nullable_element_t nullable_boolean = {{LATTICE_NULLABLE}, &boolean_element};
static const nullable_element_t nullable_char = {{LATTICE_NULLABLE}, &char_element};
static const nullable_element_t nullable_string = {{LATTICE_NULLABLE}, &string_element};

const lattice_element_t *canonical_nullable_scalar(lattice_type_t non_null) {
    switch (non_null) {
        case LATTICE_INTEGER:
            return &nullable_integer.base;
        case LATTICE_REAL:
            return &nullable_real.base;
        case LATTICE_NUMERIC:
            return &nullable_numeric.base;
        case LATTICE_BOOLEAN:
            return &nullable_boolean.base;
        case LATTICE_CHAR:
            return &nullable_char.base;
        case LATTICE_STRING:
            return &nullable_string.base;
        default:
            return &top_element;
    }
}

/** @brief True lattice element singleton. */
static const lattice_element_t true_element = {.type = LATTICE_TRUE};

/** @brief False lattice element singleton. */
static const lattice_element_t false_element = {.type = LATTICE_FALSE};

/** @brief Function lattice element singleton. */
static const lattice_element_t function_element = {.type = LATTICE_FUNCTION};

/** @brief Array lattice element singleton. */
static const lattice_element_t array_element = {.type = LATTICE_ARRAY};

/** @brief User-defined object lattice element singleton. */
static const lattice_element_t user_defined_object_element = {.type = LATTICE_USER_DEFINED_OBJECT};

/** @brief Bottom lattice element singleton. */
static const lattice_element_t bottom_element = {.type = LATTICE_BOTTOM};

const lattice_element_t *make_top_element() {
    return &top_element;
}

const lattice_element_t *make_not_null_element() {
    return &not_null_element;
}

const lattice_element_t *make_null_element() {
    return &null_element;
}

const lattice_element_t *make_numeric_element() {
    return &numeric_element;
}

const lattice_element_t *make_integer_element() {
    return &integer_element;
}

const lattice_element_t *make_integer_range_element(arena_t *arena, int64_t min, int64_t max) {
    switch (goat_classify_integer_range(min, max)) {
        case GOAT_RANGE_INVALID:
            return make_bottom_element();
        case GOAT_RANGE_CONSTANT:
            return make_integer_constant_element(arena, min);
        case GOAT_RANGE_FULL:
            return make_integer_element();
        case GOAT_RANGE_BOUNDED:
            break;
    }
    integer_range_element_t *element = alloc_from_arena(arena, sizeof(integer_range_element_t));
    element->base.type = LATTICE_INTEGER_RANGE;
    element->min = min;
    element->max = max;
    element->members = NULL;
    return &element->base;
}

const lattice_element_t *make_integer_constant_element(arena_t *arena, int64_t value) {
    integer_constant_element_t *element =
        alloc_from_arena(arena, sizeof(integer_constant_element_t));
    element->base.type = LATTICE_INTEGER_CONSTANT;
    element->value = value;
    return &element->base;
}

const lattice_element_t *make_real_element() {
    return &real_element;
}

const lattice_element_t *make_real_constant_element(arena_t *arena, double value) {
    real_constant_element_t *element = alloc_from_arena(arena, sizeof(real_constant_element_t));
    element->base.type = LATTICE_REAL_CONSTANT;
    element->value = value;
    return &element->base;
}

const lattice_element_t *make_string_element() {
    return &string_element;
}

const lattice_element_t *make_string_constant_element(arena_t *arena, string_view_t value) {
    string_constant_element_t *element = alloc_from_arena(arena, sizeof(string_constant_element_t));
    element->base.type = LATTICE_STRING_CONSTANT;
    element->value = value;
    return &element->base;
}

const lattice_element_t *make_char_element() {
    return &char_element;
}

const lattice_element_t *make_char_constant_element(arena_t *arena, uint32_t value) {
    char_constant_element_t *element = alloc_from_arena(arena, sizeof(char_constant_element_t));
    element->base.type = LATTICE_CHAR_CONSTANT;
    element->value = value;
    return &element->base;
}

bool get_string_view_from_constant(arena_t *arena,
                                   const lattice_element_t *element,
                                   string_view_t *view) {
    if (element->type == LATTICE_STRING_CONSTANT) {
        *view = ((const string_constant_element_t *)element)->value;
        return true;
    }
    if (element->type == LATTICE_CHAR_CONSTANT) {
        uint32_t value = ((const char_constant_element_t *)element)->value;
        gchar_t *buffer = alloc_from_arena(arena, 2 * sizeof(gchar_t));
        buffer[0] = value;
        buffer[1] = 0;
        *view = (string_view_t){buffer, 1};
        return true;
    }
    return false;
}

const lattice_element_t *make_boolean_element() {
    return &boolean_element;
}

const lattice_element_t *make_true_element() {
    return &true_element;
}

const lattice_element_t *make_false_element() {
    return &false_element;
}

const lattice_element_t *make_function_element() {
    return &function_element;
}

const lattice_element_t *make_known_function_element(arena_t *arena,
                                                     struct node_t *node,
                                                     struct abstract_call_frame_t *owner) {
    known_function_element_t *value = alloc_from_arena(arena, sizeof(*value));
    *value = (known_function_element_t){{LATTICE_KNOWN_FUNCTION}, node, owner};
    return &value->base;
}

const lattice_element_t *make_builtin_function_element(arena_t *arena,
                                                       const struct builtin_function_t *builtin) {
    known_function_element_t *value = alloc_zeroed_from_arena(arena, sizeof(*value));
    value->base.type = LATTICE_KNOWN_FUNCTION;
    value->builtin = builtin;
    return &value->base;
}

const lattice_element_t *make_array_element() {
    return &array_element;
}

const lattice_element_t *make_typed_array_element(arena_t *arena, lattice_type_t element_type) {
    if (element_type == LATTICE_TOP || element_type == LATTICE_NULLABLE)
        return make_array_element();
    assert(element_type >= LATTICE_TOP && element_type <= LATTICE_BYTE_ARRAY);
    assert(element_type != LATTICE_INTEGER_RANGE && element_type != LATTICE_INTEGER_CONSTANT
           && element_type != LATTICE_REAL_CONSTANT && element_type != LATTICE_STRING_CONSTANT
           && element_type != LATTICE_CHAR_CONSTANT && element_type != LATTICE_TYPED_ARRAY
           && element_type != LATTICE_KNOWN_FUNCTION);
    typed_array_element_t *element = alloc_from_arena(arena, sizeof(typed_array_element_t));
    element->base.type = LATTICE_TYPED_ARRAY;
    element->element_type = element_type;
    return &element->base;
}

static const lattice_element_t byte_array_element = {.type = LATTICE_BYTE_ARRAY};

const lattice_element_t *make_byte_array_element(void) {
    return &byte_array_element;
}

const lattice_element_t *make_user_defined_object_element() {
    return &user_defined_object_element;
}

const lattice_element_t *make_bottom_element() {
    return &bottom_element;
}

const lattice_element_t *make_nullable_element(arena_t *arena, const lattice_element_t *value) {
    switch (value->type) {
        case LATTICE_NULL:
        case LATTICE_BOTTOM:
            return make_null_element();
        case LATTICE_NOT_NULL:
        case LATTICE_TOP:
            return make_top_element();
        case LATTICE_NULLABLE:
            return value;
        default: {
            nullable_element_t *result = alloc_from_arena(arena, sizeof(*result));
            *result = (nullable_element_t){{LATTICE_NULLABLE}, value};
            return &result->base;
        }
    }
}

const lattice_element_t *lattice_widen_nullable(const lattice_element_t *value) {
    return value->type == LATTICE_NULLABLE ? make_top_element() : value;
}

/** @brief Remove null from a domain before applying the ordinary lattice operations. */
static const lattice_element_t *without_null(const lattice_element_t *value) {
    switch (value->type) {
        case LATTICE_TOP:
            return make_not_null_element();
        case LATTICE_NULL:
            return make_bottom_element();
        case LATTICE_NULLABLE:
            return ((const nullable_element_t *)value)->non_null;
        default:
            return value;
    }
}

static bool includes_null(const lattice_element_t *value) {
    return value->type == LATTICE_NULL || value->type == LATTICE_NULLABLE
           || value->type == LATTICE_TOP;
}

/** @brief Joins NOT_NULL with another lattice element. */
static const lattice_element_t *lattice_join_not_null(const lattice_element_t *right) {
    if (right->type == LATTICE_TOP || right->type == LATTICE_NULL) {
        return make_top_element();
    }
    return make_not_null_element();
}

/** @brief Joins NULL with another lattice element. */
static const lattice_element_t *lattice_join_null(const lattice_element_t *right) {
    if (right->type == LATTICE_BOTTOM || right->type == LATTICE_NULL) {
        return make_null_element();
    }
    return make_top_element();
}

/** @brief Joins NUMERIC with another lattice element. */
static const lattice_element_t *lattice_join_numeric(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
            return make_numeric_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins INTEGER with another lattice element. */
static const lattice_element_t *lattice_join_integer(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
            return make_integer_element();

        case LATTICE_NUMERIC:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
            return make_numeric_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** Convert a bounded integer operand to the canonical finite-set representation. */
static integer_set_t integer_members(const lattice_element_t *value) {
    if (value->type == LATTICE_INTEGER_CONSTANT) {
        int64_t n = ((const integer_constant_element_t *)value)->value;
        return integer_set_range(n, n);
    }
    const integer_range_element_t *range = (const integer_range_element_t *)value;
    return range->members ? *range->members : integer_set_range(range->min, range->max);
}

static bool same_members(const integer_set_t *a, const integer_set_t *b) {
    return a->interval == b->interval && a->count == b->count
           && !memcmp(a->values, b->values, a->count * sizeof(*a->values));
}

static const lattice_element_t *from_members(arena_t *arena, integer_set_t set) {
    if (!set.count)
        return make_bottom_element();
    int64_t min = set.values[0], max = set.values[set.count - 1];
    if (set.interval || (uint64_t)max - (uint64_t)min == set.count - 1)
        return make_integer_range_element(arena, min, max);

    typedef struct {
        integer_range_element_t range;
        integer_set_t members;
    } sparse_range_t;

    sparse_range_t *value = alloc_from_arena(arena, sizeof(*value));
    value->members = set;
    value->range = (integer_range_element_t){{LATTICE_INTEGER_RANGE}, min, max, &value->members};
    return &value->range.base;
}

static const lattice_element_t *
join_members(arena_t *arena, const lattice_element_t *left, const lattice_element_t *right) {
    if (lattice_equal(left, right))
        return left;
    integer_set_t a = integer_members(left), b = integer_members(right);
    integer_set_t joined = integer_set_union(&a, &b);
    if (same_members(&a, &joined))
        return left;
    if (same_members(&b, &joined))
        return right;
    return from_members(arena, joined);
}

static bool range_contains(const integer_range_element_t *range, int64_t n) {
    return range->members ? integer_set_contains(range->members, n)
                          : n >= range->min && n <= range->max;
}

/** @brief Joins a bounded integer domain with another lattice element. */
static const lattice_element_t *join_bounded_integer(arena_t *arena,
                                                     const lattice_element_t *left,
                                                     const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
            return left;

        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_INTEGER_RANGE:
            return join_members(arena, left, right);

        case LATTICE_INTEGER:
            return make_integer_element();

        case LATTICE_NUMERIC:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
            return make_numeric_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins REAL with another lattice element. */
static const lattice_element_t *lattice_join_real(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
            return make_real_element();

        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
            return make_numeric_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Abstract real equality: all NaNs agree; signed zeros remain distinct. */
static bool same_real_constant(double left, double right) {
    if (isnan(left) || isnan(right)) {
        return isnan(left) && isnan(right);
    }
    return left == right && (left != 0.0 || !!signbit(left) == !!signbit(right));
}

static bool same_string_constant(string_view_t left, string_view_t right) {
    return left.length == right.length
           && (!left.length || !MEMCMP(left.data, right.data, left.length));
}

bool lattice_equal(const lattice_element_t *left, const lattice_element_t *right) {
    if (left == right)
        return true;
    if (left->type != right->type)
        return false;
    switch (left->type) {
        case LATTICE_NULLABLE:
            return lattice_equal(without_null(left), without_null(right));
        case LATTICE_INTEGER_RANGE: {
            const integer_range_element_t *a = (const integer_range_element_t *)left;
            const integer_range_element_t *b = (const integer_range_element_t *)right;
            if (a->min != b->min || a->max != b->max)
                return false;
            if (!a->members || !b->members)
                return a->members == b->members;
            return same_members(a->members, b->members);
        }
        case LATTICE_INTEGER_CONSTANT:
            return ((const integer_constant_element_t *)left)->value
                   == ((const integer_constant_element_t *)right)->value;
        case LATTICE_REAL_CONSTANT:
            return same_real_constant(((const real_constant_element_t *)left)->value,
                                      ((const real_constant_element_t *)right)->value);
        case LATTICE_CHAR_CONSTANT:
            return ((const char_constant_element_t *)left)->value
                   == ((const char_constant_element_t *)right)->value;
        case LATTICE_STRING_CONSTANT:
            return same_string_constant(((const string_constant_element_t *)left)->value,
                                        ((const string_constant_element_t *)right)->value);
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
            return same_function_targets(left, right);
        case LATTICE_TYPED_ARRAY:
            return ((const typed_array_element_t *)left)->element_type
                   == ((const typed_array_element_t *)right)->element_type;
        case LATTICE_USER_DEFINED_OBJECT:
            /* Module scopes carry provenance under this tag. Distinct scopes cannot be coalesced.
             */
            return false;
        default:
            return true;
    }
}

/** @brief Joins REAL_CONSTANT with another lattice element. */
static const lattice_element_t *lattice_join_real_constant(const lattice_element_t *left,
                                                           const lattice_element_t *right) {
    const real_constant_element_t *left_constant = (const real_constant_element_t *)left;

    switch (right->type) {
        case LATTICE_BOTTOM:
            return left;

        case LATTICE_REAL_CONSTANT: {
            const real_constant_element_t *right_constant = (const real_constant_element_t *)right;

            if (same_real_constant(left_constant->value, right_constant->value)) {
                return left;
            }

            return make_real_element();
        }

        case LATTICE_REAL:
            return make_real_element();

        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
            return make_numeric_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins STRING with another lattice element. */
static const lattice_element_t *lattice_join_string(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
            return make_string_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins STRING_CONSTANT with another lattice element. */
static const lattice_element_t *lattice_join_string_constant(const lattice_element_t *left,
                                                             const lattice_element_t *right) {
    const string_constant_element_t *left_constant = (const string_constant_element_t *)left;

    switch (right->type) {
        case LATTICE_BOTTOM:
            return left;

        case LATTICE_STRING_CONSTANT: {
            const string_constant_element_t *right_constant =
                (const string_constant_element_t *)right;

            if (same_string_constant(left_constant->value, right_constant->value)) {
                return left;
            }

            return make_string_element();
        }

        case LATTICE_STRING:
            return make_string_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins CHAR with another lattice element. */
static const lattice_element_t *lattice_join_char(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
            return make_char_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins CHAR_CONSTANT with another lattice element. */
static const lattice_element_t *lattice_join_char_constant(const lattice_element_t *left,
                                                           const lattice_element_t *right) {
    const char_constant_element_t *left_constant = (const char_constant_element_t *)left;

    switch (right->type) {
        case LATTICE_BOTTOM:
            return left;

        case LATTICE_CHAR_CONSTANT: {
            const char_constant_element_t *right_constant = (const char_constant_element_t *)right;

            if (left_constant->value == right_constant->value) {
                return left;
            }

            return make_char_element();
        }

        case LATTICE_CHAR:
            return make_char_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins BOOLEAN with another lattice element. */
static const lattice_element_t *lattice_join_boolean(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
            return make_boolean_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins TRUE with another lattice element. */
static const lattice_element_t *lattice_join_true(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_TRUE:
            return make_true_element();

        case LATTICE_BOOLEAN:
        case LATTICE_FALSE:
            return make_boolean_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins FALSE with another lattice element. */
static const lattice_element_t *lattice_join_false(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_FALSE:
            return make_false_element();

        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
            return make_boolean_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins FUNCTION with another lattice element. */
static const lattice_element_t *lattice_join_function(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return make_function_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins ARRAY with another lattice element. */
static const lattice_element_t *lattice_join_array(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
            return make_array_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins TYPED_ARRAY with another lattice element. */
static const lattice_element_t *lattice_join_typed_array(arena_t *arena,
                                                         const lattice_element_t *left,
                                                         const lattice_element_t *right) {
    const typed_array_element_t *left_array = (const typed_array_element_t *)left;

    switch (right->type) {
        case LATTICE_BOTTOM:
            return left;

        case LATTICE_TYPED_ARRAY: {
            const typed_array_element_t *right_array = (const typed_array_element_t *)right;

            if (left_array->element_type == right_array->element_type) {
                return left;
            }

            const lattice_element_t left_type = {.type = left_array->element_type};
            const lattice_element_t right_type = {.type = right_array->element_type};
            const lattice_element_t *element = lattice_join_coarse(arena, &left_type, &right_type);
            return make_typed_array_element(arena, element->type);
        }

        case LATTICE_ARRAY:
            return make_array_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_not_null_element();
    }

    return make_top_element();
}

/** @brief Joins USER_DEFINED_OBJECT with another lattice element. */
static const lattice_element_t *lattice_join_user_defined_object(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_BOTTOM:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_user_defined_object_element();

        case LATTICE_TOP:
        case LATTICE_NULL:
            return make_top_element();

        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
            return make_not_null_element();
    }

    return make_top_element();
}

const lattice_element_t *
lattice_join(arena_t *arena, const lattice_element_t *left, const lattice_element_t *right) {
    if (left == right || right->type == LATTICE_BOTTOM || left->type == LATTICE_TOP)
        return left;
    if (left->type == LATTICE_BOTTOM || right->type == LATTICE_TOP)
        return right;
    if (!includes_null(left) && !includes_null(right))
        return lattice_join_coarse(arena, left, right);
    const lattice_element_t *part =
        lattice_join_coarse(arena, without_null(left), without_null(right));
    if (left->type == LATTICE_NULLABLE && lattice_equal(part, without_null(left)))
        return left;
    if (right->type == LATTICE_NULLABLE && lattice_equal(part, without_null(right)))
        return right;
    return make_nullable_element(arena, part);
}

const lattice_element_t *
lattice_join_coarse(arena_t *arena, const lattice_element_t *left, const lattice_element_t *right) {
    left = lattice_widen_nullable(left);
    right = lattice_widen_nullable(right);
    if (left->type == LATTICE_BYTE_ARRAY || right->type == LATTICE_BYTE_ARRAY) {
        const lattice_element_t *other = left->type == LATTICE_BYTE_ARRAY ? right : left;
        if (other->type == LATTICE_BYTE_ARRAY || other->type == LATTICE_BOTTOM)
            return make_byte_array_element();
        return lattice_join_coarse(arena, make_user_defined_object_element(), other);
    }
    if (left == right || right->type == LATTICE_BOTTOM)
        return left;
    if (has_function_targets(left) && has_function_targets(right))
        return join_function_targets(arena, left, right);

    switch (left->type) {
        case LATTICE_TOP:
            return make_top_element();

        case LATTICE_NOT_NULL:
            return lattice_join_not_null(right);

        case LATTICE_NULL:
            return lattice_join_null(right);

        case LATTICE_NUMERIC:
            return lattice_join_numeric(right);

        case LATTICE_INTEGER:
            return lattice_join_integer(right);

        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
            return join_bounded_integer(arena, left, right);

        case LATTICE_REAL:
            return lattice_join_real(right);

        case LATTICE_REAL_CONSTANT:
            return lattice_join_real_constant(left, right);

        case LATTICE_STRING:
            return lattice_join_string(right);

        case LATTICE_STRING_CONSTANT:
            return lattice_join_string_constant(left, right);

        case LATTICE_CHAR:
            return lattice_join_char(right);

        case LATTICE_CHAR_CONSTANT:
            return lattice_join_char_constant(left, right);

        case LATTICE_BOOLEAN:
            return lattice_join_boolean(right);

        case LATTICE_TRUE:
            return lattice_join_true(right);

        case LATTICE_FALSE:
            return lattice_join_false(right);

        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return lattice_join_function(right);

        case LATTICE_ARRAY:
            return lattice_join_array(right);

        case LATTICE_TYPED_ARRAY:
            return lattice_join_typed_array(arena, left, right);

        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return lattice_join_user_defined_object(right);

        case LATTICE_BOTTOM:
            return right;
    }

    return make_top_element();
}

/** @brief Meets NOT_NULL with another lattice element. */
static const lattice_element_t *lattice_meet_not_null(const lattice_element_t *right) {
    if (right->type == LATTICE_TOP || right->type == LATTICE_NOT_NULL) {
        return make_not_null_element();
    }
    if (right->type == LATTICE_NULL) {
        return make_bottom_element();
    }
    return right;
}

/** @brief Meets NULL with another lattice element. */
static const lattice_element_t *lattice_meet_null(const lattice_element_t *right) {
    if (right->type == LATTICE_TOP || right->type == LATTICE_NULL) {
        return make_null_element();
    }
    return make_bottom_element();
}

/** @brief Meets NUMERIC with another lattice element. */
static const lattice_element_t *lattice_meet_numeric(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
            return make_numeric_element();

        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
            return right;

        case LATTICE_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets INTEGER with another lattice element. */
static const lattice_element_t *lattice_meet_integer(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
            return make_integer_element();

        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
            return right;

        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets INTEGER_RANGE with another lattice element. */
static const lattice_element_t *lattice_meet_integer_range(arena_t *arena,
                                                           const lattice_element_t *left,
                                                           const lattice_element_t *right) {
    const integer_range_element_t *left_range = (const integer_range_element_t *)left;

    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
            return left;

        case LATTICE_INTEGER_RANGE: {
            integer_set_t a = integer_members(left), b = integer_members(right);
            integer_set_t common = integer_set_intersection(&a, &b);
            if (same_members(&a, &common))
                return left;
            if (same_members(&b, &common))
                return right;
            return from_members(arena, common);
        }

        case LATTICE_INTEGER_CONSTANT: {
            const integer_constant_element_t *right_constant =
                (const integer_constant_element_t *)right;

            if (range_contains(left_range, right_constant->value)) {
                return right;
            }

            return make_bottom_element();
        }

        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets INTEGER_CONSTANT with another lattice element. */
static const lattice_element_t *lattice_meet_integer_constant(const lattice_element_t *left,
                                                              const lattice_element_t *right) {
    const integer_constant_element_t *left_constant = (const integer_constant_element_t *)left;

    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
            return left;

        case LATTICE_INTEGER_RANGE: {
            const integer_range_element_t *right_range = (const integer_range_element_t *)right;

            if (range_contains(right_range, left_constant->value)) {
                return left;
            }

            return make_bottom_element();
        }

        case LATTICE_INTEGER_CONSTANT: {
            const integer_constant_element_t *right_constant =
                (const integer_constant_element_t *)right;

            if (left_constant->value == right_constant->value) {
                return left;
            }

            return make_bottom_element();
        }

        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets REAL with another lattice element. */
static const lattice_element_t *lattice_meet_real(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_REAL:
            return make_real_element();

        case LATTICE_REAL_CONSTANT:
            return right;

        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets REAL_CONSTANT with another lattice element. */
static const lattice_element_t *lattice_meet_real_constant(const lattice_element_t *left,
                                                           const lattice_element_t *right) {
    const real_constant_element_t *left_constant = (const real_constant_element_t *)left;

    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_REAL:
            return left;

        case LATTICE_REAL_CONSTANT: {
            const real_constant_element_t *right_constant = (const real_constant_element_t *)right;

            if (same_real_constant(left_constant->value, right_constant->value)) {
                return left;
            }

            return make_bottom_element();
        }

        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_NULL:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets STRING with another lattice element. */
static const lattice_element_t *lattice_meet_string(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_STRING:
            return make_string_element();

        case LATTICE_STRING_CONSTANT:
            return right;

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets STRING_CONSTANT with another lattice element. */
static const lattice_element_t *lattice_meet_string_constant(const lattice_element_t *left,
                                                             const lattice_element_t *right) {
    const string_constant_element_t *left_constant = (const string_constant_element_t *)left;

    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_STRING:
            return left;

        case LATTICE_STRING_CONSTANT: {
            const string_constant_element_t *right_constant =
                (const string_constant_element_t *)right;

            if (same_string_constant(left_constant->value, right_constant->value)) {
                return left;
            }

            return make_bottom_element();
        }

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets CHAR with another lattice element. */
static const lattice_element_t *lattice_meet_char(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_CHAR:
            return make_char_element();

        case LATTICE_CHAR_CONSTANT:
            return right;

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets CHAR_CONSTANT with another lattice element. */
static const lattice_element_t *lattice_meet_char_constant(const lattice_element_t *left,
                                                           const lattice_element_t *right) {
    const char_constant_element_t *left_constant = (const char_constant_element_t *)left;

    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_CHAR:
            return left;

        case LATTICE_CHAR_CONSTANT: {
            const char_constant_element_t *right_constant = (const char_constant_element_t *)right;

            if (left_constant->value == right_constant->value) {
                return left;
            }

            return make_bottom_element();
        }

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets BOOLEAN with another lattice element. */
static const lattice_element_t *lattice_meet_boolean(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_BOOLEAN:
            return make_boolean_element();

        case LATTICE_TRUE:
        case LATTICE_FALSE:
            return right;

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets TRUE with another lattice element. */
static const lattice_element_t *lattice_meet_true(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
            return make_true_element();

        case LATTICE_FALSE:
        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets FALSE with another lattice element. */
static const lattice_element_t *lattice_meet_false(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_BOOLEAN:
        case LATTICE_FALSE:
            return make_false_element();

        case LATTICE_TRUE:
        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets FUNCTION with another lattice element. */
static const lattice_element_t *lattice_meet_function(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return make_function_element();

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets ARRAY with another lattice element. */
static const lattice_element_t *lattice_meet_array(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_ARRAY:
            return make_array_element();

        case LATTICE_TYPED_ARRAY:
            return right;

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets TYPED_ARRAY with another lattice element. */
static const lattice_element_t *lattice_meet_typed_array(arena_t *arena,
                                                         const lattice_element_t *left,
                                                         const lattice_element_t *right) {
    const typed_array_element_t *left_array = (const typed_array_element_t *)left;

    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_ARRAY:
            return left;

        case LATTICE_TYPED_ARRAY: {
            const typed_array_element_t *right_array = (const typed_array_element_t *)right;

            if (left_array->element_type == right_array->element_type) {
                return left;
            }

            const lattice_element_t left_type = {.type = left_array->element_type};
            const lattice_element_t right_type = {.type = right_array->element_type};
            const lattice_element_t *element = lattice_meet(arena, &left_type, &right_type);
            return make_typed_array_element(arena, element->type);
        }

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Meets USER_DEFINED_OBJECT with another lattice element. */
static const lattice_element_t *lattice_meet_user_defined_object(const lattice_element_t *right) {
    switch (right->type) {
        case LATTICE_TOP:
        case LATTICE_NOT_NULL:
        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return make_user_defined_object_element();

        case LATTICE_NULL:
        case LATTICE_NUMERIC:
        case LATTICE_INTEGER:
        case LATTICE_INTEGER_RANGE:
        case LATTICE_INTEGER_CONSTANT:
        case LATTICE_REAL:
        case LATTICE_REAL_CONSTANT:
        case LATTICE_STRING:
        case LATTICE_STRING_CONSTANT:
        case LATTICE_CHAR:
        case LATTICE_CHAR_CONSTANT:
        case LATTICE_BOOLEAN:
        case LATTICE_TRUE:
        case LATTICE_FALSE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
        case LATTICE_ARRAY:
        case LATTICE_TYPED_ARRAY:
        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

const lattice_element_t *
lattice_meet(arena_t *arena, const lattice_element_t *left, const lattice_element_t *right) {
    if (left == right || right->type == LATTICE_TOP)
        return left;
    if (left->type == LATTICE_TOP)
        return right;
    if (left->type == LATTICE_NULLABLE || right->type == LATTICE_NULLABLE) {
        const lattice_element_t *part =
            lattice_meet(arena, without_null(left), without_null(right));
        return includes_null(left) && includes_null(right) ? make_nullable_element(arena, part)
                                                           : part;
    }
    if (left->type == LATTICE_BYTE_ARRAY || right->type == LATTICE_BYTE_ARRAY) {
        const lattice_element_t *other = left->type == LATTICE_BYTE_ARRAY ? right : left;
        return other->type == LATTICE_TOP || other->type == LATTICE_NOT_NULL
                       || other->type == LATTICE_USER_DEFINED_OBJECT
                       || other->type == LATTICE_BYTE_ARRAY
                   ? make_byte_array_element()
                   : make_bottom_element();
    }
    if (has_function_targets(left)) {
        if (right->type == LATTICE_TOP || right->type == LATTICE_NOT_NULL
            || right->type == LATTICE_FUNCTION)
            return left;
        if (has_function_targets(right))
            return meet_function_targets(arena, left, right);
    }
    if (has_function_targets(right)
        && (left->type == LATTICE_TOP || left->type == LATTICE_NOT_NULL
            || left->type == LATTICE_FUNCTION))
        return right;

    switch (left->type) {
        case LATTICE_TOP:
            return right;

        case LATTICE_NOT_NULL:
            return lattice_meet_not_null(right);

        case LATTICE_NULL:
            return lattice_meet_null(right);

        case LATTICE_NUMERIC:
            return lattice_meet_numeric(right);

        case LATTICE_INTEGER:
            return lattice_meet_integer(right);

        case LATTICE_INTEGER_RANGE:
            return lattice_meet_integer_range(arena, left, right);

        case LATTICE_INTEGER_CONSTANT:
            return lattice_meet_integer_constant(left, right);

        case LATTICE_REAL:
            return lattice_meet_real(right);

        case LATTICE_REAL_CONSTANT:
            return lattice_meet_real_constant(left, right);

        case LATTICE_STRING:
            return lattice_meet_string(right);

        case LATTICE_STRING_CONSTANT:
            return lattice_meet_string_constant(left, right);

        case LATTICE_CHAR:
            return lattice_meet_char(right);

        case LATTICE_CHAR_CONSTANT:
            return lattice_meet_char_constant(left, right);

        case LATTICE_BOOLEAN:
            return lattice_meet_boolean(right);

        case LATTICE_TRUE:
            return lattice_meet_true(right);

        case LATTICE_FALSE:
            return lattice_meet_false(right);

        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return lattice_meet_function(right);

        case LATTICE_ARRAY:
            return lattice_meet_array(right);

        case LATTICE_TYPED_ARRAY:
            return lattice_meet_typed_array(arena, left, right);

        case LATTICE_BYTE_ARRAY:
        case LATTICE_USER_DEFINED_OBJECT:
            return lattice_meet_user_defined_object(right);

        case LATTICE_BOTTOM:
            return make_bottom_element();
    }

    return make_bottom_element();
}

/** @brief Converts a lattice type to a short human-readable string. */
static const gchar_t *lattice_type_to_string(lattice_type_t type) {
    switch (type) {
        case LATTICE_NULLABLE:
            return U"nullable";
        case LATTICE_TOP:
            return U"⊤";

        case LATTICE_BOTTOM:
            return U"⊥";

        case LATTICE_NOT_NULL:
            return U"not null";

        case LATTICE_NULL:
            return U"null";

        case LATTICE_NUMERIC:
            return U"numeric";

        case LATTICE_INTEGER:
            return U"integer";

        case LATTICE_INTEGER_RANGE:
            return U"integer range";

        case LATTICE_INTEGER_CONSTANT:
            return U"const integer";

        case LATTICE_REAL:
            return U"real";

        case LATTICE_REAL_CONSTANT:
            return U"const real";

        case LATTICE_STRING:
            return U"string";

        case LATTICE_STRING_CONSTANT:
            return U"const string";

        case LATTICE_CHAR:
            return U"char";

        case LATTICE_CHAR_CONSTANT:
            return U"const char";

        case LATTICE_BOOLEAN:
            return U"boolean";

        case LATTICE_TRUE:
            return U"true";

        case LATTICE_FALSE:
            return U"false";

        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return U"function";

        case LATTICE_ARRAY:
            return U"array";

        case LATTICE_TYPED_ARRAY:
            return U"array<>";

        case LATTICE_BYTE_ARRAY:
            return U"ByteArray";
        case LATTICE_USER_DEFINED_OBJECT:
            return U"object";
    }

    return U"?";
}

string_value_t lattice_to_string(const lattice_element_t *element) {
    switch (element->type) {
        case LATTICE_NULLABLE: {
            string_builder_t builder = {0};
            string_value_t part = lattice_to_string(without_null(element));
            append_static_string(&builder, U"nullable(");
            append_string_value(&builder, part);
            FREE_STRING(part);
            return append_char(&builder, U')');
        }
        case LATTICE_TOP:
            return STATIC_STRING(U"⊤");

        case LATTICE_BOTTOM:
            return STATIC_STRING(U"⊥");

        case LATTICE_NOT_NULL:
            return STATIC_STRING(U"not null");

        case LATTICE_NULL:
            return STATIC_STRING(U"null");

        case LATTICE_NUMERIC:
            return STATIC_STRING(U"numeric");

        case LATTICE_INTEGER:
            return STATIC_STRING(U"integer");

        case LATTICE_INTEGER_RANGE: {
            const integer_range_element_t *range = (const integer_range_element_t *)element;
            if (range->members) {
                string_builder_t builder = {0};
                append_char(&builder, U'{');
                for (size_t i = 0; i < range->members->count; ++i) {
                    if (i)
                        append_char(&builder, U',');
                    string_value_t n = format_string(U"%ld", range->members->values[i]);
                    append_string_value(&builder, n);
                    FREE_STRING(n);
                }
                return append_char(&builder, U'}');
            }
            return format_string(U"[%ld..%ld]", range->min, range->max);
        }

        case LATTICE_INTEGER_CONSTANT: {
            const integer_constant_element_t *constant =
                (const integer_constant_element_t *)element;
            return format_string(U"%ld", constant->value);
        }

        case LATTICE_REAL:
            return STATIC_STRING(U"real");

        case LATTICE_REAL_CONSTANT: {
            const real_constant_element_t *constant = (const real_constant_element_t *)element;
            return format_string(U"%f", constant->value);
        }

        case LATTICE_STRING:
            return STATIC_STRING(U"string");

        case LATTICE_STRING_CONSTANT: {
            const string_constant_element_t *constant = (const string_constant_element_t *)element;
            return VIEW_TO_VALUE(constant->value);
        }

        case LATTICE_CHAR:
            return STATIC_STRING(U"char");

        case LATTICE_CHAR_CONSTANT: {
            const char_constant_element_t *constant = (const char_constant_element_t *)element;
            return format_string(U"%c", (int)constant->value);
        }

        case LATTICE_BOOLEAN:
            return STATIC_STRING(U"boolean");

        case LATTICE_TRUE:
            return STATIC_STRING(U"true");

        case LATTICE_FALSE:
            return STATIC_STRING(U"false");

        case LATTICE_FUNCTION_SET:
            return describe_function_targets((const function_targets_t *)element);
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return STATIC_STRING(U"function");

        case LATTICE_ARRAY:
            return STATIC_STRING(U"array");

        case LATTICE_TYPED_ARRAY: {
            const typed_array_element_t *array = (const typed_array_element_t *)element;
            return format_string(U"array<%s>", lattice_type_to_string(array->element_type));
        }

        case LATTICE_BYTE_ARRAY:
            return STATIC_STRING(U"ByteArray");
        case LATTICE_USER_DEFINED_OBJECT:
            return STATIC_STRING(U"object");
    }

    return STATIC_STRING(U"?");
}

abstract_truth_t lattice_truth(const lattice_element_t *value) {
    switch (value->type) {
        case LATTICE_NULLABLE:
            return ABSTRACT_FALSE | lattice_truth(without_null(value));
        case LATTICE_BOTTOM:
            return ABSTRACT_NEVER;
        case LATTICE_NULL:
        case LATTICE_FALSE:
            return ABSTRACT_FALSE;
        case LATTICE_TRUE:
        case LATTICE_FUNCTION_SET:
        case LATTICE_KNOWN_FUNCTION:
        case LATTICE_FUNCTION:
            return ABSTRACT_TRUE;
        case LATTICE_INTEGER_CONSTANT:
            return ((const integer_constant_element_t *)value)->value ? ABSTRACT_TRUE
                                                                      : ABSTRACT_FALSE;
        case LATTICE_REAL_CONSTANT:
            return ((const real_constant_element_t *)value)->value != 0.0 ? ABSTRACT_TRUE
                                                                          : ABSTRACT_FALSE;
        case LATTICE_STRING_CONSTANT:
            return ((const string_constant_element_t *)value)->value.length ? ABSTRACT_TRUE
                                                                            : ABSTRACT_FALSE;
        case LATTICE_CHAR_CONSTANT:
            return ((const char_constant_element_t *)value)->value ? ABSTRACT_TRUE : ABSTRACT_FALSE;
        case LATTICE_INTEGER_RANGE: {
            const integer_range_element_t *range = (const integer_range_element_t *)value;
            if (!range_contains(range, 0))
                return ABSTRACT_TRUE;
            if (range->min == 0 && range->max == 0)
                return ABSTRACT_FALSE;
            return ABSTRACT_EITHER;
        }
        default:
            return ABSTRACT_EITHER;
    }
}
