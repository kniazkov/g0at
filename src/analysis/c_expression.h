/** @file c_expression.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Per-signature numeric expression proofs, separate from shared AST flags.
 */
#pragma once

#include "c_contract.h"
#include "goat/unicode.h"
#include "native_ownership.h"

/** @brief One pointwise representation; UNKNOWN means no expression proof. */
typedef struct c_expression_proof_t {
    struct c_expression_proof_t *next;
    const node_t *node;
    c_value_type_t type;
    c_value_type_t value_type;  /**< Generic value domain, even when C lowering is unavailable. */
    bool scalar_or_null;        /**< Every visit stayed in a supported built-in scalar domain. */
    bool may_dispatch_operator; /**< Union of receiver possibilities across visits. */
    bool discardable;           /**< Total scalar evaluation with no writes or calls. */
    const lattice_element_t *constant; /**< Exact across every generic visit, or NULL. */
} c_expression_proof_t;

/** @brief Shared by branch states during one isolated generic evaluation. */
typedef struct c_expression_context_t {
    arena_t *arena;
    c_expression_proof_t *head, *tail;
    struct function_call_graph_t *graph; /**< NULL for expression-only checking. */
    const function_summary_t *summary;
    struct c_binding_t **bindings; /**< Borrowed scalar binding accumulator; shared across paths. */
    struct c_storage_binding_t *storage_collection; /**< Mutable only during write collection. */
    const struct c_storage_binding_t *storage;      /**< Frozen physical nullable storage. */
    bool collect_storage;
    bool collect_ownership;
    bool ownership_limited;
    native_cycle_evidence_t local_cycles;
    const native_cycle_allocation_site_t *cycle_allocations;
    size_t cycle_allocation_count;
    bool cycle_repeated_allocation;
    size_t ownership_event_count;
    native_ownership_event_t *ownership_head, *ownership_tail;
    struct c_call_t *calls;
} c_expression_context_t;

/** @brief Finds a recorded proof without consulting shared AST flags. */
c_value_type_t c_expression_type(const c_expression_context_t *context, const node_t *node);

/** @brief Whether a value is directly consumed as a call argument. */
bool c_expression_is_argument(const node_t *node);

/** @brief True only for a direct lexical read or null literal in built-in null equality. */
bool c_expression_is_null_comparison_operand(const node_t *node);

/** @brief Whether a value initializes a declarator or is the RHS of a simple assignment. */
bool c_expression_is_storage_value(const node_t *node);

/** @brief Records a virtual proof; repeated visits intersect, never promote unknown facts. */
void record_c_expression(c_expression_context_t *context,
                         const node_t *node,
                         const lattice_element_t *value);

/** @brief Proves numeric operands for total arithmetic or exact numeric comparisons. */
bool c_numeric_operands(const node_t *node, const c_expression_context_t *context);

/** @brief Stable representation names for diagnostics. */
const gchar_t *c_expression_type_name(c_value_type_t type);

/** @brief Checks expressions with generic parameters; calls/control still need a body proof. */
void analyze_function_c_expressions(node_t *root);

/** @brief Returns a discardable constant proved for every visit of this signature. */
const lattice_element_t *c_expression_constant(const c_expression_context_t *context,
                                               const node_t *node);

/** @brief Exact scalar equality, preserving signed zero; NaNs are not reused. */
bool c_constants_equal(const lattice_element_t *left, const lattice_element_t *right);
