/** @file binding_identity.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Allocation facts for evaluated lexical reads and writes.
 */
#pragma once
#include "abstract_state.h"

void write_expression_binding(abstract_state_t *state,
                              const declarator_t *decl,
                              const lattice_element_t *value,
                              const struct node_t *expression,
                              const struct node_t *write);
void observe_reference_read(abstract_state_t *state, const struct node_t *read);

const struct node_t *receiver_allocation_site(const struct node_t *object,
                                              const abstract_state_t *state);
