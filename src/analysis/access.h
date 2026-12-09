/** @file access.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative access proofs independent of optimization and sampled call signatures.
 */
#pragma once
#include "common/compilation_error.h"
#include "graph/declarations.h"
#include "graph/node.h"

/** Whether a single index has a lexically proven immutable string receiver. */
bool indexes_static_string(const node_t *node);

/** Whether lexical private lookup can select a different cell with this name. */
bool has_private_slot(const node_t *observer, string_view_t name);

/** Returns the unambiguous own field when its cell is accessible at the read. */
const declarator_t *
readable_own_field(const node_t *site, const node_t *observer, string_view_t name);

/** @brief Rejects definite denials; all other operations retain their VM checks. */
void analyze_access(node_t *root, arena_t *errors, compilation_error_t **list);
/** @brief Whether a function needs runtime access semantics not represented by the native ABI. */
bool function_needs_access_checks(const node_t *function);
/** @brief Primitive receiver proofs may discharge otherwise unknown property accesses. */
bool function_signature_needs_access_checks(const function_summary_t *summary);
/** @brief Folds only closed scalar expressions, preserving declarations, scopes and reads. */
void simplify_access_safe_expressions(node_t *root, arena_t *arena);

/** @brief Explicit modifiers or foreign AST bindings preclude identity-erasing optimizations. */
bool requires_access_safe_optimization(const node_t *root);
