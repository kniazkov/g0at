/** @file integer_set.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded sets of possible signed integer values.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** The fifth distinct value widens the union to its inclusive interval hull. */
enum {
    INTEGER_SET_LIMIT = 4
};

/** Exact sets store sorted, unique members. Intervals store their two endpoints.
 * Initialize with {0} for the empty set or use integer_set_range for a nonempty one.
 */
typedef struct {
    int64_t values[INTEGER_SET_LIMIT];
    size_t count;
    bool interval;
} integer_set_t;

integer_set_t integer_set_range(int64_t min, int64_t max);
bool integer_set_contains(const integer_set_t *set, int64_t value);
integer_set_t integer_set_union(const integer_set_t *left, const integer_set_t *right);
integer_set_t integer_set_intersection(const integer_set_t *left, const integer_set_t *right);
