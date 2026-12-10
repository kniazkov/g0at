/** @file function_targets.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Bounded sets of Goat function bodies and their lexical activations.
 */
#pragma once

#include "lattice.h"

enum {
    FUNCTION_TARGET_LIMIT = 4
};

/** Sorted, distinct, arena-owned targets. Singletons use LATTICE_KNOWN_FUNCTION. */
typedef struct {
    lattice_element_t base;
    size_t count;
    const known_function_element_t *items[FUNCTION_TARGET_LIMIT];
} function_targets_t;

static inline bool has_function_targets(const lattice_element_t *value) {
    return value->type == LATTICE_KNOWN_FUNCTION || value->type == LATTICE_FUNCTION_SET;
}

bool same_function_targets(const lattice_element_t *left, const lattice_element_t *right);
const lattice_element_t *join_function_targets(arena_t *arena,
                                               const lattice_element_t *left,
                                               const lattice_element_t *right);
const lattice_element_t *meet_function_targets(arena_t *arena,
                                               const lattice_element_t *left,
                                               const lattice_element_t *right);
string_value_t describe_function_targets(const function_targets_t *targets);
