/** @file function_call.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Abstract invocation of known function bodies.
 */
#pragma once

#include "abstract_state.h"
#include "lattice.h"

/** Scalar read from the current closure's own activation, if proven. */
const lattice_element_t *captured_scalar(const abstract_state_t *state, const declarator_t *decl);

/** @brief Evaluates a known callable; unknown calls invalidate captured facts. */
const lattice_element_t *interpret_function_call(const lattice_element_t *function,
                                                 const lattice_element_t *const *args,
                                                 size_t count,
                                                 abstract_state_t *caller);

/** Interpret an AST call with its lexical site and any retained setter argument identities. */
const lattice_element_t *
interpret_call_with_arguments(const node_t *site,
                              const lattice_element_t *function,
                              const lattice_element_t *const *args,
                              size_t count,
                              abstract_state_t *caller,
                              const allocation_identity_t *const *identities);

/** Transfer the setter summary at an immediate call without visiting deferred code. */
const lattice_element_t *apply_setter_writes(const lattice_element_t *callee,
                                             const allocation_identity_t *const *identities,
                                             size_t count,
                                             abstract_state_t *state);

/** @brief Saves the state of a normal return before its path terminates. */
void collect_abstract_return(abstract_state_t *state);
