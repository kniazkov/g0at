/** @file comparison.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Shared implementation of comparison expression nodes.
 */
#pragma once
#include "binary_operation.h"
#include "lib/collections/comparison.h"

/** Read a signed integer literal used as a comparison bound. */
bool comparison_integer_literal(node_t *literal, int64_t *value);

/** True only for a direct null test of a known built-in nullable scalar binding. */
bool comparison_refines_nullable_scalar(node_t *condition, abstract_state_t *state);

/** Refine the two post-condition states for a direct comparison against an integer or null. */
void refine_comparison_branches(node_t *condition, abstract_state_t *yes, abstract_state_t *no);

comparison_kind_t node_comparison_kind(node_type_t type);
expression_t *create_comparison_node(arena_t *arena,
                                     comparison_kind_t kind,
                                     expression_t *left,
                                     expression_t *right);
