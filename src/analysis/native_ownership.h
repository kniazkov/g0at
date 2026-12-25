/** @file native_ownership.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Report-only ownership proofs, independent of VM identities and native ABI.
 */
#pragma once

#include "goat/unicode.h"

#include <stdbool.h>
#include <stddef.h>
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

typedef struct native_ownership_identity_t native_ownership_identity_t;

typedef struct {
    native_ownership_kind_t kind;
    native_ownership_origin_t origin;
    const native_ownership_identity_t *identity;
} native_ownership_fact_t;

/** @brief Slot identity independent of the value retained at the slot. */
typedef enum {
    NATIVE_OWNERSHIP_SLOT_NONE,
    NATIVE_OWNERSHIP_SLOT_ELEMENT,
    NATIVE_OWNERSHIP_SLOT_FIELD,
} native_ownership_slot_kind_t;

typedef struct {
    native_ownership_slot_kind_t kind;
    size_t index;
    const declarator_t *field;
} native_ownership_slot_t;

/** @brief Immutable captured value; storing it never reevaluates a lexical binding. */
typedef struct native_ownership_edge_t {
    const struct native_ownership_edge_t *next;
    native_ownership_slot_t slot;
    native_ownership_fact_t fact;
} native_ownership_edge_t;

/** @brief Fresh token for one abstract allocation, not merely a repeated AST site. */
struct native_ownership_identity_t {
    const node_t *site;
    const native_ownership_edge_t *edges; /**< Finalized immutable constructor slots. */
};

/** @brief Immutable pending constructor; cloned paths share earlier snapshots. */
typedef struct native_ownership_builder_t {
    const struct native_ownership_builder_t *outer;
    const node_t *site;
    const native_ownership_edge_t *edges;
    bool valid;
} native_ownership_builder_t;

/** @brief A path-local replacement of one container's immutable slot list. */
typedef struct native_ownership_overlay_t {
    const struct native_ownership_overlay_t *next;
    const native_ownership_identity_t *identity;
    const native_ownership_edge_t *edges;
} native_ownership_overlay_t;

/** @brief The VM retains a receiver during key and RHS evaluation; model that root too. */
typedef struct native_ownership_receiver_t {
    const struct native_ownership_receiver_t *outer;
    const node_t *access;
    const native_ownership_identity_t *identity;
    bool valid;
} native_ownership_receiver_t;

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
    bool slot_access; /**< Read/write instead of constructor retention. */
    native_ownership_fact_t fact;
    native_ownership_slot_t retained; /**< NONE for ordinary read/write/expression events. */
    const node_t *allocation_site;    /**< Diagnostic origin, never a memory address. */
    const node_t *receiver_site;      /**< Accessed container origin, independent of slot value. */
} native_ownership_event_t;

/** @brief Unique evaluated allocation syntax sites within one supplemental pass. */
typedef struct native_cycle_allocation_site_t {
    const struct native_cycle_allocation_site_t *next;
    const node_t *site;
} native_cycle_allocation_site_t;

/** @brief Local graph observations, never an outer-call allocation budget.
 * Counts are maxima of individual observed snapshots, not cumulative allocation bounds.
 */
typedef struct {
    bool observed;   /**< A composite graph was visited. */
    bool unknown;    /**< Graph/path evidence was lost or incomplete. */
    size_t cyclic;   /**< Maximum number of identities lying on a known directed cycle. */
    size_t retained; /**< Maximum union of identities reachable from known cycles. */
} native_cycle_evidence_t;

/** @brief Inspect retained overlay edges, including allocations no longer lexically rooted. */
native_cycle_evidence_t native_ownership_cycle_snapshot(const abstract_state_t *state);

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

/** @brief Start a constructor before its element/field evaluation. */
void native_ownership_begin_container(abstract_state_t *state, const node_t *node);

/** @brief Capture an evaluated array element before evaluating the next. */
void native_ownership_capture_element(abstract_state_t *state,
                                      const node_t *array,
                                      size_t index,
                                      const node_t *expression,
                                      const lattice_element_t *value);

/** @brief Finalize an allocation token only after successful construction. */
void native_ownership_finish_container(abstract_state_t *state,
                                       const node_t *node,
                                       const lattice_element_t *value);

/** @brief Effective class accounts for lexical, reachable and pending retained owners. */
native_ownership_fact_t native_ownership_effective(const abstract_state_t *state,
                                                   native_ownership_fact_t fact);

/** @brief Retain the actual evaluated receiver before keys or RHS execute. */
const native_ownership_receiver_t *native_ownership_begin_access(abstract_state_t *state,
                                                                 const node_t *access);

/** @brief Prove one existing own field or in-range array slot using the evaluated key. */
native_ownership_slot_t native_ownership_access_slot(const abstract_state_t *state,
                                                     const native_ownership_receiver_t *receiver,
                                                     const lattice_element_t *key,
                                                     bool write);

/** @brief Consume the retained receiver and publish a known slot result, if proved. */
bool native_ownership_read_slot(abstract_state_t *state,
                                const native_ownership_receiver_t *receiver,
                                native_ownership_slot_t slot);

/** @brief Consume the retained receiver, replacing only the evaluated existing slot. */
bool native_ownership_write_slot(abstract_state_t *state,
                                 const native_ownership_receiver_t *receiver,
                                 native_ownership_slot_t slot,
                                 const node_t *assignment,
                                 const node_t *rhs,
                                 const lattice_element_t *value);

/** @brief Return current retained edges, including a state-specific proved replacement. */
const native_ownership_edge_t *native_ownership_edges(const abstract_state_t *state,
                                                      const native_ownership_identity_t *identity);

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
