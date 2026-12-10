/** @file closure.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Private scalar bindings retained after a lexical activation exits.
 */
#pragma once

#include "abstract_state.h"

typedef struct closure_environment_t closure_environment_t;

/** Capture a directly returned function only when its lexical cells stay private. */
const closure_environment_t *capture_environment(const struct node_t *factory,
                                                 const struct node_t *closure,
                                                 abstract_state_t *exits);

/** Load a mutable binding for one call and commit its normal exit without
 * leaking the temporary binding into a different activation of the same AST. */
bool enter_closure(const closure_environment_t *env, abstract_state_t *state);
void leave_closure(const closure_environment_t *env,
                   abstract_state_t *state,
                   const abstract_state_t *caller);
void join_closure_cells(abstract_state_t *result,
                        const abstract_state_t *left,
                        const abstract_state_t *right);

const lattice_element_t *find_capture(const closure_environment_t *environment,
                                      const declarator_t *decl);
