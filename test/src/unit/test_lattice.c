/**
 * @file test_lattice.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Lattice examples, boundaries, and algebraic laws.
 */
#include "test_lattice.h"

#include "analysis/addition.h"
#include "analysis/bitwise.h"
#include "analysis/c_contract.h"
#include "analysis/comparison.h"
#include "analysis/division.h"
#include "analysis/function_targets.h"
#include "analysis/integer_set.h"
#include "analysis/lattice.h"
#include "analysis/modulo.h"
#include "analysis/multiplication.h"
#include "analysis/power.h"
#include "analysis/subtraction.h"
#include "analysis/unary_operation.h"
#include "analysis/update.h"
#include "builtins/registry.h"
#include "graph/node.h"
#include "lib/memory/allocate.h"
#include "lib/strings/string_ext.h"
#include "test_macro.h"

#include <math.h>
#include <stdio.h>

/** @brief Compares abstract values without using join, meet, or display strings. */
static bool equal(const lattice_element_t *a, const lattice_element_t *b) {
    if (a->type != b->type) {
        return false;
    }
    switch (a->type) {
        case LATTICE_NULLABLE:
            return equal(((const nullable_element_t *)a)->non_null,
                         ((const nullable_element_t *)b)->non_null);
        case LATTICE_INTEGER_CONSTANT:
            return ((const integer_constant_element_t *)a)->value
                   == ((const integer_constant_element_t *)b)->value;
        case LATTICE_INTEGER_RANGE: {
            const integer_range_element_t *x = (const integer_range_element_t *)a;
            const integer_range_element_t *y = (const integer_range_element_t *)b;
            if (x->min != y->min || x->max != y->max || !!x->members != !!y->members)
                return false;
            if (x->members) {
                if (x->members->count != y->members->count)
                    return false;
                for (size_t i = 0; i < x->members->count; ++i)
                    if (x->members->values[i] != y->members->values[i])
                        return false;
            }
            return true;
        }
        case LATTICE_REAL_CONSTANT: {
            double x = ((const real_constant_element_t *)a)->value;
            double y = ((const real_constant_element_t *)b)->value;
            if (isnan(x)) {
                return isnan(y);
            }
            if (x == 0.0 && y == 0.0) {
                return !!signbit(x) == !!signbit(y);
            }
            return x == y;
        }
        case LATTICE_STRING_CONSTANT: {
            string_view_t x = ((const string_constant_element_t *)a)->value;
            string_view_t y = ((const string_constant_element_t *)b)->value;
            return x.length == y.length && (!x.length || !MEMCMP(x.data, y.data, x.length));
        }
        case LATTICE_FUNCTION_SET: {
            const function_targets_t *x = (const function_targets_t *)a;
            const function_targets_t *y = (const function_targets_t *)b;
            if (x->count != y->count)
                return false;
            for (size_t i = 0; i < x->count; ++i)
                if (!equal(&x->items[i]->base, &y->items[i]->base))
                    return false;
            return true;
        }
        case LATTICE_KNOWN_FUNCTION: {
            const known_function_element_t *x = (const known_function_element_t *)a;
            const known_function_element_t *y = (const known_function_element_t *)b;
            return x->node == y->node && x->owner == y->owner && x->builtin == y->builtin;
        }
        case LATTICE_TYPED_ARRAY:
            return ((const typed_array_element_t *)a)->element_type
                   == ((const typed_array_element_t *)b)->element_type;
        default:
            return true;
    }
}

bool test_lattice_examples() {
    arena_t *arena = create_arena(8);
    const lattice_element_t *one = make_integer_constant_element(arena, 1);
    const lattice_element_t *three = make_integer_constant_element(arena, 3);
    const lattice_element_t *r13 = make_integer_range_element(arena, 1, 3);
    const lattice_element_t *choices = lattice_join(arena, one, three);
    ASSERT(!lattice_equal(choices, r13));
    const lattice_element_t *r35 = make_integer_range_element(arena, 3, 5);
    const lattice_element_t *real = make_real_constant_element(arena, 1.0);
    const lattice_element_t *str = make_string_constant_element(arena, (string_view_t){U"a", 1});
    const lattice_element_t *str_copy =
        make_string_constant_element(arena, (string_view_t){U"a!", 1});
    const lattice_element_t *other = make_string_constant_element(arena, (string_view_t){U"b", 1});

    struct {
        const lattice_element_t *left, *right, *join, *meet;
    } cases[] = {

        {choices, make_integer_constant_element(arena, 2), r13, make_bottom_element()},
        {choices, r13, r13, choices},
        {choices, one, choices, one},
        {r13, r35, make_integer_range_element(arena, 1, 5), three},
        {r13, one, r13, one},
        {r13,
         make_integer_range_element(arena, 5, 8),
         make_integer_range_element(arena, 1, 8),
         make_bottom_element()},
        {one, real, make_numeric_element(), make_bottom_element()},
        {make_integer_element(),
         make_real_element(),
         make_numeric_element(),
         make_bottom_element()},
        {make_numeric_element(), one, make_numeric_element(), one},
        {make_true_element(), make_false_element(), make_boolean_element(), make_bottom_element()},
        {make_boolean_element(), make_true_element(), make_boolean_element(), make_true_element()},
        {str, str_copy, str, str},
        {str, other, make_string_element(), make_bottom_element()},
        {str, make_string_element(), make_string_element(), str},
        {one, str, make_not_null_element(), make_bottom_element()},
        {one, make_null_element(), make_nullable_element(arena, one), make_bottom_element()},
        {make_null_element(), make_not_null_element(), make_top_element(), make_bottom_element()}};

    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        ASSERT(equal(lattice_join(arena, cases[i].left, cases[i].right), cases[i].join));
        ASSERT(equal(lattice_join(arena, cases[i].right, cases[i].left), cases[i].join));
        ASSERT(equal(lattice_meet(arena, cases[i].left, cases[i].right), cases[i].meet));
        ASSERT(equal(lattice_meet(arena, cases[i].right, cases[i].left), cases[i].meet));
    }
    destroy_arena(arena);
    return true;
}

bool test_nullable_operators(void) {
    arena_t *arena = create_arena(8);
    const lattice_element_t *seven = make_integer_constant_element(arena, 7);
    const lattice_element_t *value = make_nullable_element(arena, seven);
    const lattice_element_t *top = make_top_element();
    const lattice_element_t *(*ops[])(arena_t *,
                                      const lattice_element_t *,
                                      const lattice_element_t *) = {lattice_add,
                                                                    lattice_subtract,
                                                                    lattice_multiply,
                                                                    lattice_divide,
                                                                    lattice_modulo,
                                                                    lattice_power};
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); ++i) {
        ASSERT(ops[i](arena, value, seven) == top);
        const lattice_element_t *result = ops[i](arena, seven, value);
        ASSERT(result->type != LATTICE_BOTTOM && lattice_equal(result, ops[i](arena, seven, top)));
    }
    ASSERT(lattice_bitwise(arena, value, seven, BIT_OR) == top);
    ASSERT(lattice_bitwise(arena, seven, value, BIT_OR) == make_integer_element());
    ASSERT(lattice_bitwise_not(arena, value) == top);
    ASSERT(lattice_unary(arena, value, true) == top);
    ASSERT(lattice_update(arena, value, false) == top);
    ASSERT(lattice_compare(value, seven, COMPARE_EQUAL) == make_boolean_element());
    ASSERT(lattice_compare(make_null_element(), value, COMPARE_EQUAL) == make_boolean_element());
    ASSERT(lattice_may_dispatch_operator(
        make_nullable_element(arena, make_user_defined_object_element())));
    ASSERT(classify_c_value_type(value->type) == C_VALUE_UNKNOWN);
    ASSERT(make_typed_array_element(arena, value->type) == make_array_element());
    destroy_arena(arena);
    return true;
}

bool test_lattice_nullable() {
    arena_t *arena = create_arena(8);
    const lattice_element_t *seven = make_integer_constant_element(arena, 7);
    const lattice_element_t *eight = make_integer_constant_element(arena, 8);
    const lattice_element_t *nil = make_null_element();
    const lattice_element_t *value = lattice_join(arena, nil, seven);
    ASSERT(value->type == LATTICE_NULLABLE
           && ((const nullable_element_t *)value)->non_null == seven);
    ASSERT(lattice_equal(value, lattice_join(arena, make_integer_constant_element(arena, 7), nil)));
    ASSERT(!lattice_equal(value, make_nullable_element(arena, eight)));
    ASSERT(make_nullable_element(arena, value) == value);
    ASSERT(make_nullable_element(arena, nil) == nil);
    ASSERT(make_nullable_element(arena, make_bottom_element()) == nil);
    ASSERT(make_nullable_element(arena, make_not_null_element()) == make_top_element());
    ASSERT(make_nullable_element(arena, make_top_element()) == make_top_element());
    ASSERT(lattice_join(arena, value, seven) == value);
    ASSERT(lattice_equal(lattice_join(arena, value, eight),
                         make_nullable_element(arena, make_integer_range_element(arena, 7, 8))));
    ASSERT(lattice_meet(arena, value, make_integer_element()) == seven);
    ASSERT(lattice_meet(arena, value, make_string_element()) == make_bottom_element());
    ASSERT(lattice_meet(arena, value, make_nullable_element(arena, eight)) == nil);
    ASSERT(lattice_meet(arena, value, nil) == nil);
    ASSERT(lattice_widen_nullable(value) == make_top_element());
    ASSERT(lattice_widen_nullable(seven) == seven);
    ASSERT(lattice_join_coarse(arena, nil, seven) == make_top_element());
    ASSERT(lattice_join_coarse(arena, value, seven) == make_top_element());
    ASSERT(lattice_truth(value) == ABSTRACT_EITHER);
    ASSERT(lattice_truth(make_nullable_element(arena, make_false_element())) == ABSTRACT_FALSE);
    string_value_t display = lattice_to_string(value);
    ASSERT(
        string_view_equals(VALUE_TO_VIEW(display), VALUE_TO_VIEW(STATIC_STRING(U"nullable(7)"))));
    FREE_STRING(display);
    destroy_arena(arena);
    return true;
}

bool test_lattice_boundaries() {
    arena_t *arena = create_arena(8);
    ASSERT(make_integer_range_element(arena, 5, 1)->type == LATTICE_BOTTOM);
    const lattice_element_t *single = make_integer_range_element(arena, 7, 7);
    ASSERT(single->type == LATTICE_INTEGER_CONSTANT);
    ASSERT(((const integer_constant_element_t *)single)->value == 7);
    ASSERT(make_integer_range_element(arena, INT64_MIN, INT64_MAX)->type == LATTICE_INTEGER);
    const lattice_element_t *low = make_integer_constant_element(arena, INT64_MIN);
    const lattice_element_t *high = make_integer_constant_element(arena, INT64_MAX);
    const lattice_element_t *extremes = lattice_join(arena, low, high);
    ASSERT(extremes->type == LATTICE_INTEGER_RANGE);
    ASSERT(lattice_truth(extremes) == ABSTRACT_TRUE);
    ASSERT(lattice_equal(lattice_meet(arena, extremes, high), high));
    ASSERT(equal(lattice_meet(arena,
                              make_integer_range_element(arena, INT64_MIN, 0),
                              make_integer_range_element(arena, 0, INT64_MAX)),
                 make_integer_constant_element(arena, 0)));
    ASSERT(equal(lattice_join(arena, make_integer_range_element(arena, 5, 1), high), high));
    ASSERT(equal(make_integer_range_element(arena, INT64_MIN, INT64_MIN), low));
    ASSERT(equal(make_integer_range_element(arena, INT64_MAX, INT64_MAX), high));

    const lattice_element_t *nan1 = make_real_constant_element(arena, NAN);
    const lattice_element_t *nan2 = make_real_constant_element(arena, -NAN);
    ASSERT(lattice_join(arena, nan1, nan1)->type == LATTICE_REAL_CONSTANT);
    ASSERT(lattice_meet(arena, nan1, nan1)->type == LATTICE_REAL_CONSTANT);
    ASSERT(equal(lattice_join(arena, nan1, nan2), nan1));
    ASSERT(equal(lattice_meet(arena, nan1, nan2), nan1));
    const lattice_element_t *pos = make_real_constant_element(arena, 0.0);
    const lattice_element_t *neg = make_real_constant_element(arena, -0.0);
    ASSERT(lattice_join(arena, pos, neg)->type == LATTICE_REAL);
    ASSERT(lattice_meet(arena, pos, neg)->type == LATTICE_BOTTOM);
    ASSERT(equal(lattice_join(arena, neg, neg), neg));
    ASSERT(equal(lattice_meet(arena, pos, pos), pos));
    const lattice_element_t *inf = make_real_constant_element(arena, INFINITY);
    const lattice_element_t *minus_inf = make_real_constant_element(arena, -INFINITY);
    ASSERT(equal(lattice_join(arena, inf, inf), inf));
    ASSERT(equal(lattice_meet(arena, inf, inf), inf));
    ASSERT(lattice_join(arena, inf, minus_inf)->type == LATTICE_REAL);
    ASSERT(lattice_meet(arena, inf, minus_inf)->type == LATTICE_BOTTOM);
    ASSERT(lattice_join(arena, nan1, inf)->type == LATTICE_REAL);
    ASSERT(lattice_meet(arena, nan1, inf)->type == LATTICE_BOTTOM);
    destroy_arena(arena);
    return true;
}

bool test_lattice_arrays() {
    arena_t *arena = create_arena(8);

    struct {
        lattice_type_t left, right, join, meet;
    } cases[] = {{LATTICE_INTEGER, LATTICE_NUMERIC, LATTICE_NUMERIC, LATTICE_INTEGER},
                 {LATTICE_INTEGER, LATTICE_REAL, LATTICE_NUMERIC, LATTICE_BOTTOM},
                 {LATTICE_INTEGER, LATTICE_STRING, LATTICE_NOT_NULL, LATTICE_BOTTOM},
                 {LATTICE_TRUE, LATTICE_FALSE, LATTICE_BOOLEAN, LATTICE_BOTTOM},
                 {LATTICE_TRUE, LATTICE_BOOLEAN, LATTICE_BOOLEAN, LATTICE_TRUE},
                 {LATTICE_NULL, LATTICE_INTEGER, LATTICE_TOP, LATTICE_BOTTOM},
                 {LATTICE_NULL, LATTICE_NOT_NULL, LATTICE_TOP, LATTICE_BOTTOM},
                 {LATTICE_BOTTOM, LATTICE_INTEGER, LATTICE_INTEGER, LATTICE_BOTTOM},
                 {LATTICE_TOP, LATTICE_INTEGER, LATTICE_TOP, LATTICE_INTEGER},
                 {LATTICE_ARRAY, LATTICE_NOT_NULL, LATTICE_NOT_NULL, LATTICE_ARRAY},
                 {LATTICE_FUNCTION, LATTICE_FUNCTION, LATTICE_FUNCTION, LATTICE_FUNCTION}};

    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        const lattice_element_t *left = make_typed_array_element(arena, cases[i].left);
        const lattice_element_t *right = make_typed_array_element(arena, cases[i].right);
        const lattice_element_t *join = make_typed_array_element(arena, cases[i].join);
        const lattice_element_t *meet = make_typed_array_element(arena, cases[i].meet);
        ASSERT(equal(lattice_join(arena, left, right), join));
        ASSERT(equal(lattice_join(arena, right, left), join));
        ASSERT(equal(lattice_meet(arena, left, right), meet));
        ASSERT(equal(lattice_meet(arena, right, left), meet));
    }
    const lattice_element_t *empty = make_typed_array_element(arena, LATTICE_BOTTOM);
    ASSERT(empty->type == LATTICE_TYPED_ARRAY);
    ASSERT(lattice_meet(arena, empty, make_null_element())->type == LATTICE_BOTTOM);
    ASSERT(make_typed_array_element(arena, LATTICE_TOP)->type == LATTICE_ARRAY);
    destroy_arena(arena);
    return true;
}

static bool law(bool holds, const char *name, size_t i, size_t j, size_t k) {
    if (!holds) {
        printf("Lattice law '%s' failed for sample indices %zu, %zu, %zu\n", name, i, j, k);
    }
    return holds;
}

bool test_lattice_laws() {
    arena_t *values = create_arena(8);
    size_t builtin_count;
    const builtin_function_t *const *builtins = get_builtin_functions(&builtin_count);
    const lattice_element_t **samples =
        alloc_from_arena(values, (72 + builtin_count) * sizeof(*samples));
    size_t count = 0;
    const lattice_element_t *generic[] = {make_top_element(),
                                          make_not_null_element(),
                                          make_null_element(),
                                          make_numeric_element(),
                                          make_integer_element(),
                                          make_real_element(),
                                          make_string_element(),
                                          make_boolean_element(),
                                          make_true_element(),
                                          make_false_element(),
                                          make_function_element(),
                                          make_array_element(),
                                          make_user_defined_object_element(),
                                          make_bottom_element()};
    for (size_t i = 0; i < sizeof(generic) / sizeof(*generic); i++) {
        samples[count++] = generic[i];
        samples[count++] = make_typed_array_element(values, generic[i]->type);
    }
    node_t function_a = {0}, function_b = {0};
    samples[count++] = make_known_function_element(values, &function_a, NULL);
    samples[count++] = make_known_function_element(values, &function_a, NULL);
    samples[count++] = make_known_function_element(values, &function_b, NULL);
    samples[count] = lattice_join(values, samples[count - 1], samples[count - 2]);
    ++count;
    for (size_t i = 0; i < builtin_count; i++)
        samples[count++] = make_builtin_function_element(values, builtins[i]);
    int64_t integers[] = {INT64_MIN, -1, 0, 1, INT64_MAX};
    for (size_t i = 0; i < sizeof(integers) / sizeof(*integers); i++) {
        samples[count++] = make_integer_constant_element(values, integers[i]);
    }
    samples[count++] = make_integer_range_element(values, INT64_MIN, 0);
    samples[count++] = lattice_join(values,
                                    make_integer_constant_element(values, -1),
                                    make_integer_constant_element(values, 1));
    samples[count] = make_nullable_element(values, samples[count - 1]);
    ++count;
    samples[count++] = make_integer_range_element(values, -2, 1);
    samples[count++] = make_integer_range_element(values, 0, INT64_MAX);
    samples[count++] = make_integer_range_element(values, 2, 3);
    double reals[] = {-INFINITY, -1.5, -0.0, 0.0, 1.5, INFINITY, NAN, -NAN};
    for (size_t i = 0; i < sizeof(reals) / sizeof(*reals); i++) {
        samples[count++] = make_real_constant_element(values, reals[i]);
    }
    samples[count++] = make_string_constant_element(values, (string_view_t){U"", 0});
    samples[count++] = make_string_constant_element(values, (string_view_t){U"a", 1});
    samples[count++] = make_string_constant_element(values, (string_view_t){U"b", 1});
    samples[count++] = make_string_constant_element(values, (string_view_t){U"a\0b", 3});
    samples[count++] = make_nullable_element(values, make_integer_constant_element(values, 7));
    samples[count++] = make_nullable_element(values, make_integer_range_element(values, 2, 8));
    samples[count++] =
        make_nullable_element(values, make_typed_array_element(values, LATTICE_INTEGER));
    samples[count++] = make_nullable_element(values, make_true_element());
    for (size_t i = 0; i < count; i++) {
        arena_t *arena = create_arena(8);
        const lattice_element_t *a = samples[i];
        ASSERT(law(equal(lattice_join(arena, a, a), a), "join idempotence", i, i, i));
        ASSERT(law(equal(lattice_meet(arena, a, a), a), "meet idempotence", i, i, i));
        ASSERT(equal(lattice_join(arena, a, make_bottom_element()), a));
        ASSERT(equal(lattice_meet(arena, a, make_top_element()), a));
        ASSERT(lattice_join(arena, a, make_top_element())->type == LATTICE_TOP);
        ASSERT(lattice_meet(arena, a, make_bottom_element())->type == LATTICE_BOTTOM);
        for (size_t j = 0; j < count; j++) {
            const lattice_element_t *b = samples[j];
            ASSERT(law(lattice_equal(a, b) == equal(a, b), "structural equality", i, j, 0));
            const lattice_element_t *join = lattice_join(arena, a, b);
            const lattice_element_t *meet = lattice_meet(arena, a, b);
            ASSERT(law(equal(join, lattice_join(arena, b, a)), "join commutativity", i, j, 0));
            ASSERT(law(equal(meet, lattice_meet(arena, b, a)), "meet commutativity", i, j, 0));
            ASSERT(law(equal(lattice_join(arena, a, meet), a), "join absorption", i, j, 0));
            ASSERT(law(equal(lattice_meet(arena, a, join), a), "meet absorption", i, j, 0));
            for (size_t k = 0; k < count; k++) {
                const lattice_element_t *c = samples[k];
                ASSERT(law(equal(lattice_join(arena, join, c),
                                 lattice_join(arena, a, lattice_join(arena, b, c))),
                           "join associativity",
                           i,
                           j,
                           k));
                ASSERT(law(equal(lattice_meet(arena, meet, c),
                                 lattice_meet(arena, a, lattice_meet(arena, b, c))),
                           "meet associativity",
                           i,
                           j,
                           k));
            }
        }
        destroy_arena(arena);
    }
    destroy_arena(values);
    return true;
}

/** Build the reference subsets in either order to exercise canonicalization. */
static integer_set_t integer_subset(unsigned mask, bool reverse) {
    integer_set_t set = {0};
    for (int i = 0; i < 5; ++i) {
        int value = reverse ? 4 - i : i;
        if (mask & (1u << value)) {
            integer_set_t one = integer_set_range(value, value);
            set = integer_set_union(&set, &one);
        }
    }
    return set;
}

bool test_bounded_integer_sets(void) {
    for (unsigned a = 0; a < 32; ++a) {
        integer_set_t left = integer_subset(a, false);
        for (unsigned b = 0; b < 32; ++b) {
            integer_set_t right = integer_subset(b, true);
            integer_set_t joined = integer_set_union(&left, &right);
            integer_set_t common = integer_set_intersection(&left, &right);
            ASSERT(joined.interval == ((a | b) == 31));
            for (int v = -1; v <= 5; ++v) {
                unsigned bit = v < 0 ? 0 : 1u << v;
                ASSERT(integer_set_contains(&joined, v) == !!((a | b) & bit));
                ASSERT(integer_set_contains(&common, v) == !!((a & b) & bit));
            }
            for (size_t i = 1; i < joined.count; ++i)
                ASSERT(joined.values[i - 1] < joined.values[i]);
        }
    }
    integer_set_t low = integer_set_range(INT64_MIN, INT64_MIN + 2);
    integer_set_t high = integer_set_range(INT64_MAX - 1, INT64_MAX);
    integer_set_t hull = integer_set_union(&low, &high);
    ASSERT(hull.interval && hull.values[0] == INT64_MIN && hull.values[1] == INT64_MAX);
    ASSERT(integer_set_contains(&hull, 0));
    integer_set_t upper = integer_set_range(INT64_MAX - 4, INT64_MAX);
    integer_set_t lower = integer_set_range(INT64_MIN, INT64_MAX - 2);
    integer_set_t overlap = integer_set_intersection(&upper, &lower);
    ASSERT(!overlap.interval && overlap.count == 3 && overlap.values[2] == INT64_MAX - 2);
    return true;
}
