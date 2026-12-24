/**
 * @file abstract_state.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Abstract interpreter state: current facts and declaration summaries.
 *
 * A current value describes one program point; a declaration summary accumulates
 * observations across points. Only normally continuing paths supply current values
 * to a join, while terminated paths still contribute history. Confusing those two
 * roles can turn a valid observation into an invalid constant-folding proof.
 * @see join_abstract_states, flush_abstract_state, widen_loop_state
 */

#pragma once

#include "collector.h"
#include "common/control_flow.h"
#include "lib/collections/avl_tree.h"
#include "lib/collections/value.h"
#include "native_ownership.h"

typedef struct abstract_state_t abstract_state_t;
typedef struct declarator_t declarator_t;
typedef struct lattice_element_t lattice_element_t;

/** Shared by branches of a protected body. NULL state means no throw reached it. */
typedef struct {
    abstract_state_t *state;
    const lattice_element_t *value;
} abstract_handler_t;

/** @brief Borrowed accumulators for the current loop; shared by branch clones. */
typedef struct {
    abstract_handler_t *handler; /**< Handler in scope at the loop destination. */
    abstract_state_t *breaks;
    abstract_state_t *continues;
} abstract_loop_t;

/** Save a continuing path at the nearest loop, unwinding inner handlers. */
void collect_abstract_loop_jump(const abstract_state_t *state, bool next);

void collect_abstract_throw(abstract_state_t *state, const lattice_element_t *value);

enum {
    CLOSURE_CELL_LIMIT = 8
};

/** Each factory invocation owns a distinct cell. Branches copy its current value. */
typedef struct {
    const struct closure_environment_t *environment;
    const lattice_element_t *value;
} closure_cell_t;

typedef struct {
    size_t count;
    closure_cell_t items[CLOSURE_CELL_LIMIT];
} closure_cells_t;

/**
 * @brief Mutable abstract state used during abstract interpretation.
 *
 * The state owns the AVL tree and its pair objects. It does not own declarators or lattice
 * elements.
 */
struct abstract_state_t {
    closure_cells_t cells;
    abstract_handler_t *handler; /**< Borrowed nearest local handler. */

    /**
     * @brief Arena used for allocating derived lattice elements.
     *
     * The state does not own the arena.
     */
    arena_t *arena;

    /** @brief Optional borrowed collector, shared by branch states. */
    analysis_collector_t *collector;

    /** @brief Mapping from declarators to lattice-pair records. */
    avl_tree_t *values;

    /** @brief Current abstract control-flow mode. */
    control_flow_t control_flow;
    abstract_loop_t *loop; /**< Nearest loop transfer accumulators. */

    /** @brief Borrowed return-summary accumulator (NULL/BOTTOM initially); shared across branches.
     */
    const lattice_element_t **return_value;

    /** @brief Borrowed activation and shared evaluation budget. */
    struct abstract_call_frame_t *call_frame;
    size_t *call_budget;
    /** Reachability runs after specialization analysis and can only consume its results. */
    bool signatures_frozen;

    /** @brief An untracked write may have shadowed root-provided names. */
    bool builtin_bindings_unknown;
    /** A direct argument read borrowed by a proven non-escaping setter. */
    const struct node_t *borrowed_read;
    bool concurrent_bindings; /**< Shared mutable facts cannot survive concurrent execution. */
    bool module_constants; /**< Preserve original file-scope constants in module analysis only. */

    /** @brief Shared failure flag for isolated return-type analysis; NULL during normal analysis.
     */
    bool *type_analysis_incomplete;

    /** @brief Optional caller vertex during call discovery or recursive type solving. */
    struct function_call_graph_node_t *call_graph_node;

    /** @brief Recursive type group being solved; never used by ordinary interpretation. */
    struct recursive_type_group_t *recursive_group;

    /** @brief Optional expression proof accumulator; never used by ordinary interpretation. */
    struct c_expression_context_t *c_expressions;
    /** Independent diagnostic-only ownership state; never consulted by VM identity analysis. */
    const native_ownership_binding_t *ownership;
    const native_ownership_builder_t *ownership_builder;
    const native_ownership_overlay_t *ownership_overlay;
    const native_ownership_receiver_t *ownership_receiver;
    bool ownership_explicit_write; /**< Generic setter is followed by a proved RHS transfer. */
    const node_t *ownership_last_node;
    native_ownership_fact_t ownership_last;
};

/**
 * @brief Creates an empty abstract state.
 *
 * The provided arena is stored for later lattice operations, but is not owned by the state.
 */
abstract_state_t *create_abstract_state(arena_t *arena);

/**
 * @brief Clones an abstract state.
 *
 * Current values and summaries are isolated by copy-on-write; control flow is copied.
 * Declarators, immutable lattice values, the collector, and return-output slot remain borrowed.
 * Either state may be destroyed first; shared arenas must outlive both.
 * @return Newly allocated clone, or NULL if `state` is NULL.
 */
abstract_state_t *clone_abstract_state(const abstract_state_t *state);

/** One abstract evaluation of an allocation site. Identity is the arena-owned token's address. */
typedef struct {
    const struct node_t *site;
} allocation_identity_t;

const allocation_identity_t *create_allocation_identity(arena_t *arena, const struct node_t *site);

/** Drop this identity from every alias in the current state when its reference escapes. */
void forget_allocation_identity(abstract_state_t *state, const allocation_identity_t *id);

/** Attach identity after writing an object binding. Ordinary writes discard the old identity. */
void record_binding_identity(abstract_state_t *state,
                             const declarator_t *decl,
                             const allocation_identity_t *identity);
const allocation_identity_t *get_binding_identity(const abstract_state_t *state,
                                                  const declarator_t *decl);

/**
 * @brief Sets the current abstract value for a declarator.
 * @return Previous current abstract value if the declarator was already present, otherwise NULL.
 */
const lattice_element_t *set_in_abstract_state(abstract_state_t *state,
                                               const declarator_t *declarator,
                                               const lattice_element_t *value);

/**
 * @brief Gets the current abstract value for a declarator.
 *
 * Does not return the accumulated summary.
 * @return Current abstract value if present, otherwise NULL.
 */
const lattice_element_t *get_from_abstract_state(const abstract_state_t *state,
                                                 const declarator_t *declarator);

/**
 * @brief Checks whether the state contains a declarator entry.
 * @return `true` if the declarator exists in the state, `false` otherwise.
 */
bool abstract_state_contains(const abstract_state_t *state, const declarator_t *declarator);

/**
 * @brief Joins two abstract states.
 *
 * Joins summaries from both paths; only FLOW_NORMAL paths contribute current values.
 * Missing current entries on continuing paths mean NULL. Keeps declarations from either input.
 * @return Newly allocated joined abstract state, or NULL if either input state is NULL.
 */
abstract_state_t *join_abstract_states(const abstract_state_t *left, const abstract_state_t *right);

/** @brief Writes accumulated summaries from the state into AST declarators. */
void flush_abstract_state(const abstract_state_t *state);

/** @brief Destroys an abstract state. */
void destroy_abstract_state(abstract_state_t *state);

/** @brief Records a write at its source node; the ordinary setter uses the declaration node. */
const lattice_element_t *set_in_abstract_state_at(abstract_state_t *state,
                                                  const declarator_t *declarator,
                                                  const lattice_element_t *value,
                                                  const node_t *node);

/** @brief Records current values after merging branches at node. */
void collect_joined_abstract_state(const abstract_state_t *state, const node_t *node);

/** Narrow an existing binding on one path without recording an assignment or changing its summary.
 */
void refine_abstract_binding(abstract_state_t *state,
                             const declarator_t *declarator,
                             const lattice_element_t *value);

/** @brief Invalidates facts after an operation with unbounded effects. */
void forget_abstract_values(abstract_state_t *state);

/** @brief Same VM forget operation, after a separately proven ownership-only slot transfer. */
void forget_abstract_values_after_ownership_slot(abstract_state_t *state);

/** Forget caller-visible facts, preserving only proven private scalar cells at this call site. */
void forget_unknown_call_values(abstract_state_t *state, const struct node_t *site);

/** @brief Imports call effects and summaries, keeping caller-local bindings intact. */
void apply_abstract_call_state(abstract_state_t *caller,
                               const abstract_state_t *result,
                               const node_t *function,
                               bool keep_identities);

/** @brief Resets locals from an earlier invocation of the same function. */
void reset_abstract_call_locals(abstract_state_t *state, const node_t *function);

/** @brief Invalidates shared captures after self-call, preserving the caller's own locals. */
void forget_captured_abstract_values(abstract_state_t *state, const node_t *function);

/** @brief Candidate counter interval used only while it contains the joined loop head. */
typedef struct {
    const declarator_t *binding;
    const lattice_element_t *range;
} loop_counter_t;

/** @brief Joins a loop back edge and widens changing payloads to type domains.
 * Returns a new state; stable means its current facts match the previous head.
 */
abstract_state_t *widen_loop_state(const abstract_state_t *head,
                                   const abstract_state_t *back_edge,
                                   loop_counter_t counter,
                                   bool *stable);

/** @brief Conservatively detects capabilities that can start asynchronous program code. */
bool requires_concurrency_safe_optimization(const struct node_t *root);
