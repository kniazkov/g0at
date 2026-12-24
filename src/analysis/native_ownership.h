/** @file native_ownership.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Report-only ownership proofs, independent of VM identities and native ABI.
 */
#pragma once

#include "goat/unicode.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct abstract_state_t abstract_state_t;
typedef struct c_expression_context_t c_expression_context_t;
typedef struct declarator_t declarator_t;
typedef struct lattice_element_t lattice_element_t;
typedef struct node_t node_t;

/** @brief Possible ownership states; alternatives are joined, not guessed. */
typedef enum {
    NATIVE_OWNERSHIP_UNTRACKED = 0,
    NATIVE_OWNERSHIP_NONE = 1,      /**< No dynamic backing storage on this path. */
    NATIVE_OWNERSHIP_BORROWED = 2,  /**< Lifetime supplied by another owner or static storage. */
    NATIVE_OWNERSHIP_EXCLUSIVE = 4, /**< A fresh backing allocation with one known owner. */
    NATIVE_OWNERSHIP_SHARED = 8,    /**< Multiple live references to the same backing allocation. */
    NATIVE_OWNERSHIP_UNKNOWN = 15,
} native_ownership_kind_t;

/** @brief Proven backing origin; unknown is never a static lifetime proof. */
typedef enum {
    NATIVE_OWNERSHIP_ORIGIN_UNKNOWN,
    NATIVE_OWNERSHIP_ORIGIN_LITERAL,
    NATIVE_OWNERSHIP_ORIGIN_PARAMETER,
    NATIVE_OWNERSHIP_ORIGIN_ALLOCATION,
    NATIVE_OWNERSHIP_ORIGIN_ABSENT,
} native_ownership_origin_t;

/** @brief Fresh token for one abstract allocation, not merely a repeated AST site. */
typedef struct {
    const node_t *site;
} native_ownership_identity_t;

typedef struct {
    native_ownership_kind_t kind;
    native_ownership_origin_t origin;
    const native_ownership_identity_t *identity;
} native_ownership_fact_t;

/** @brief Immutable arena-owned association; cloned path states share their old lists. */
typedef struct native_ownership_binding_t {
    const struct native_ownership_binding_t *next;
    const declarator_t *declaration;
    native_ownership_fact_t fact;
} native_ownership_binding_t;

/** @brief Stable read/write/expression observations, joined across all visits. */
typedef struct native_ownership_event_t {
    struct native_ownership_event_t *next;
    const node_t *node;
    const declarator_t *declaration;
    bool write;
    native_ownership_fact_t fact;
} native_ownership_event_t;

/** @brief Active only inside the final isolated specialization proof. */
bool native_ownership_active(const abstract_state_t *state);

/** Avoid the supplemental pass for signatures with no observed string/composite domain. */
bool native_ownership_relevant(const c_expression_context_t *context);

/** @brief Pointwise expression result; called after ordinary C/type analysis. */
void native_ownership_observe(abstract_state_t *state,
                              const node_t *node,
                              const lattice_element_t *value);

/** @brief Generic writes discard any previous allocation identity. */
void native_ownership_reset_binding(abstract_state_t *state,
                                    const declarator_t *decl,
                                    const lattice_element_t *value);

/** @brief Seed an actual generic formal as borrowed, not owned. */
void native_ownership_seed_parameter(abstract_state_t *state,
                                     const declarator_t *decl,
                                     const lattice_element_t *value);

/** @brief Copy the just-evaluated RHS fact to a lexical cell. */
void native_ownership_assign(abstract_state_t *state,
                             const declarator_t *decl,
                             const lattice_element_t *value,
                             const node_t *expression,
                             const node_t *write);

/** @brief Unknown effects cannot establish ownership or uniqueness. */
void native_ownership_invalidate(abstract_state_t *state);

/** @brief Retain only facts true on both continuing paths. */
void native_ownership_join(abstract_state_t *result,
                           const abstract_state_t *left,
                           const abstract_state_t *right);

/** @brief Ownership is part of convergence, independent of shared VM identity. */
bool native_ownership_equal(const abstract_state_t *a, const abstract_state_t *b);

/** @brief A deterministic report uses these names instead of pointer identities. */
const gchar_t *native_ownership_kind_name(native_ownership_kind_t kind);
const gchar_t *native_ownership_origin_name(native_ownership_origin_t origin);
