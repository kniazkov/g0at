/** @file closure.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Immutable scalar bindings retained after a lexical activation exits.
 */
#pragma once

#include "abstract_state.h"

typedef struct closure_environment_t closure_environment_t;

/** Capture a directly returned function only when its lexical cells stay private and stable. */
const closure_environment_t *capture_environment(const struct node_t *factory,
                                                 const struct node_t *closure,
                                                 const abstract_state_t *exits);
const lattice_element_t *find_capture(const closure_environment_t *environment,
                                      const declarator_t *decl);
