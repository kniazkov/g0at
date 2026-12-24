/** @file c_storage.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Physical nullable storage decisions for a complete function specialization.
 */
#pragma once
#include "c_contract.h"

struct c_expression_context_t;

/** @brief Arena-owned lexical write summary, frozen before expression proof and emission. */
typedef struct c_storage_binding_t {
    struct c_storage_binding_t *next;
    const declarator_t *declaration;
    const lattice_element_t *domain;
    c_value_type_t type; /**< A fixed nullable wrapper, or UNKNOWN for old scalar storage. */
    bool saw_null;
    bool parameter;
    bool invalid;
} c_storage_binding_t;

/** @brief Record one reachable abstract write, independently of the later C proof. */
void c_storage_record_write(struct c_expression_context_t *context,
                            const declarator_t *declaration,
                            const lattice_element_t *value,
                            const node_t *site);

/** @brief Freeze decisions and return true if nullable storage needs a separate proof pass. */
bool c_storage_freeze(struct c_expression_context_t *context);

/** @brief Lookup by lexical declaration identity, not by name. */
const c_storage_binding_t *c_storage_find(const c_storage_binding_t *storage,
                                          const declarator_t *declaration);

/** @brief Physical nullable representation, if any. */
c_value_type_t c_storage_type(const c_storage_binding_t *storage, const declarator_t *declaration);
