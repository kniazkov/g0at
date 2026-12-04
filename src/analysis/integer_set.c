/** @file integer_set.c
 * @copyright 2026 Ivan Kniazkov
 * @brief Finite integer sets with an interval fallback.
 */
#include "integer_set.h"

integer_set_t integer_set_range(int64_t min, int64_t max) {
    integer_set_t result = {0};
    if (min > max)
        return result;
    /* Unsigned subtraction also covers the full signed domain. */
    if ((uint64_t)max - (uint64_t)min >= INTEGER_SET_LIMIT)
        return (integer_set_t){.values = {min, max}, .count = 2, .interval = true};
    for (;;) {
        result.values[result.count++] = min;
        if (min == max)
            return result;
        ++min;
    }
}

bool integer_set_contains(const integer_set_t *set, int64_t value) {
    if (set->interval)
        return value >= set->values[0] && value <= set->values[1];
    for (size_t i = 0; i < set->count; ++i)
        if (value == set->values[i])
            return true;
    return false;
}

static int64_t last(const integer_set_t *set) {
    return set->values[set->count - 1];
}

integer_set_t integer_set_union(const integer_set_t *left, const integer_set_t *right) {
    if (!left->count)
        return *right;
    if (!right->count)
        return *left;
    int64_t min = left->values[0] < right->values[0] ? left->values[0] : right->values[0];
    int64_t max = last(left) > last(right) ? last(left) : last(right);
    if (left->interval || right->interval)
        return integer_set_range(min, max);
    integer_set_t result = {0};
    size_t i = 0, j = 0;
    while (i < left->count || j < right->count) {
        int64_t next;
        if (j == right->count || (i < left->count && left->values[i] < right->values[j]))
            next = left->values[i++];
        else
            next = right->values[j++];
        if (result.count && last(&result) == next)
            continue;
        if (result.count == INTEGER_SET_LIMIT)
            return integer_set_range(min, max);
        result.values[result.count++] = next;
    }
    return result;
}

integer_set_t integer_set_intersection(const integer_set_t *left, const integer_set_t *right) {
    if (left->interval && right->interval)
        return integer_set_range(left->values[0] > right->values[0] ? left->values[0]
                                                                    : right->values[0],
                                 last(left) < last(right) ? last(left) : last(right));
    const integer_set_t *members = left->interval ? right : left;
    const integer_set_t *other = left->interval ? left : right;
    integer_set_t result = {0};
    for (size_t i = 0; i < members->count; ++i)
        if (integer_set_contains(other, members->values[i]))
            result.values[result.count++] = members->values[i];
    return result;
}
