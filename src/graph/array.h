/** @file array.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Array literal expressions.
 */
#pragma once
#include "expression.h"

/** @brief Ordered elements of an array literal. */
typedef struct {
    expression_t base;       /**< Expression base. */
    expression_t **elements; /**< Element expressions. */
    size_t count;            /**< Number of elements. */
} array_literal_t;

/** @brief Creates an explicit prototype-list shell; emits no array allocation. */
node_t *create_prototype_list_node(arena_t *arena);

/** @brief Creates an empty literal shell. */
node_t *create_array_node(arena_t *arena);
/** @brief Copies element pointers into the graph arena. */
void set_array_elements(node_t *node, arena_t *arena, expression_t **elements, size_t count);

/** Evaluate the literal once, optionally retaining each value for an immediate indexed read. */
const lattice_element_t *calculate_array_literal(node_t *node,
                                                 abstract_state_t *state,
                                                 arena_t *arena,
                                                 const lattice_element_t **items);
