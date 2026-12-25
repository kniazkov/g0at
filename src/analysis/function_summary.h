/** @file function_summary.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Storage for function-body analysis, independent of closure creation and node flags.
 */
#pragma once

#include "lattice.h"
#include "native_ownership.h"

#include <stdint.h>

typedef struct node_t node_t;

/** @brief Analysis progress; inconclusive is not a negative proof. */
typedef enum {
    FUNCTION_UNANALYZED = 0,
    FUNCTION_ANALYZING,
    FUNCTION_ANALYZED,
    FUNCTION_INCONCLUSIVE
} function_analysis_status_t;

/** @brief Independent proof of membership in the supported C subset. */
typedef enum {
    FUNCTION_C_UNKNOWN = 0,
    FUNCTION_C_SUPPORTED,
    FUNCTION_C_UNSUPPORTED
} function_c_support_t;

/** @brief Possible observable body effects; UNKNOWN prevents a purity proof. */
typedef enum {
    FUNCTION_EFFECT_NONE = 0,
    FUNCTION_EFFECT_INPUT = 1,
    FUNCTION_EFFECT_OUTPUT = 2,
    FUNCTION_EFFECT_EXTERNAL_READ = 4,
    FUNCTION_EFFECT_EXTERNAL_WRITE = 8,
    FUNCTION_EFFECT_UNKNOWN = 16
} function_effect_t;

typedef struct declarator_t declarator_t;

typedef enum {
    FUNCTION_CAPTURE_READ = 1,
    FUNCTION_CAPTURE_WRITE = 2
} function_capture_access_t;

/** @brief One external binding; names distinguish predefined bindings sharing a declarator. */
typedef struct function_capture_t {
    struct function_capture_t *next;
    const declarator_t *declarator;
    string_view_t name;
    uint32_t access;
} function_capture_t;

/** @brief Syntactic call site, including calls omitted by reachability-based discovery. */
typedef struct function_effect_call_t {
    struct function_effect_call_t *next;
    const node_t *site;
} function_effect_call_t;

/** @brief Generic C call proof; target is a borrowed specialization identity, not a snapshot. */
typedef struct c_call_t {
    struct c_call_t *next;
    const node_t *site;
    const struct function_summary_t *target;
} c_call_t;

/** One store on normal completion of a straight-line setter. The member access
 * retains the field name and the lexical site needed to check access at a call. */
typedef struct {
    size_t parameter_index;
    const struct member_access_t *member;
    const node_t *literal;
} parameter_field_write_t;

/**
 * @brief Arena-owned record; function and immutable lattice elements are borrowed.
 * Parameter storage belongs to the record's arena. Borrowed data must outlive the record.
 * Status describes the analysis attempt, not precision: ANALYZED may still contain TOP or UNKNOWN.
 * Capture declarations/names are borrowed from the AST; list links and access masks are owned. Call
 * sites borrow AST nodes. Type signatures do not distinguish capture values; records are not result
 * caches.
 */
typedef struct function_summary_t {
    struct function_summary_t *next; /**< Next specialization; NULL in snapshots. */
    const node_t *function;
    size_t parameter_count;
    const lattice_element_t **parameter_types; /**< Treat as immutable after registration. */
    const lattice_element_t *return_type;
    uint32_t effects; /**< Transitive may-effects; zero proves purity, UNKNOWN blocks the proof. */
    uint32_t direct_effects;  /**< Syntactic body effects, excluding called and nested bodies. */
    size_t field_write_count; /**< Zero when no unconditional sequence is proven. */
    const parameter_field_write_t *field_writes; /**< Source order, including repeated targets. */
    bool has_calls;
    c_call_t *effect_targets; /**< Call targets from complete generic operator proofs. */
    function_effect_call_t *effect_calls; /**< Arena-owned call sites, excluding nested bodies. */
    function_capture_t *captures;         /**< Arena-owned list, in first-access order. */
    function_analysis_status_t status;
    function_c_support_t c_support;
    bool
        operator_proofs_complete; /**< Unvisited receiver sites are infeasible in this signature. */
    size_t c_local_allocation_sites;  /**< Distinct proved fresh allocation syntax. */
    bool c_local_repeated_allocation; /**< Local allocation underneath a loop. */
    bool c_cycle_budget_report;       /**< Symbolic result is relevant to this specialization. */
    bool c_cycle_budget_known;
    size_t c_cycle_budget; /**< Upper envelope of retained identities, never bytes. */
    native_cycle_evidence_t c_local_cycles; /**< Snapshot witnesses, not allocation bounds. */
    bool c_ownership_inconclusive;          /**< Relevant pass stopped before complete evidence. */
    const struct native_ownership_event_t *c_ownership; /**< Diagnostic-only ownership facts. */
    struct c_expression_proof_t *c_expressions; /**< Arena-owned pointwise expression proofs. */
    const struct c_storage_binding_t
        *c_storage;      /**< Frozen physical nullable storage; not wire facts. */
    c_call_t *c_calls;   /**< Arena-owned generic call records, separate from may-call edges. */
    uint32_t c_blockers; /**< Cached failed/pending checks from the numeric C contract. */
    /** Final may-call evidence; not used for C eligibility or applied effects. */
    const struct function_call_edge_t *dependency_edges;
    size_t iterations; /**< Fixed-point evaluations; zero for nonrecursive analysis. */
} function_summary_t;

/** @brief Creates an unanalysed record with TOP types and unknown effects/C support. */
function_summary_t *
create_function_summary(arena_t *arena, const node_t *function, size_t parameter_count);

/** @brief Clears observations, preserving function identity and the parameter type key. */
void reset_function_summary(function_summary_t *summary);

/** @brief Copies mutable records and their lists; AST nodes and lattice values remain borrowed.
 */
const function_summary_t *snapshot_function_summary(arena_t *arena,
                                                    const function_summary_t *summary);

/** @brief Formats status and facts; release the result with FREE_STRING(). */
string_value_t function_summary_to_string(const function_summary_t *summary);

/** @brief Per-function signatures, in first-observation order, owned by the graph arena. */
typedef struct function_summary_set_t {
    arena_t *arena;
    const node_t *function;
    size_t parameter_count;
    function_summary_t *head;
    function_summary_t *tail;
    /** Syntactic proof that calls in this body cannot publish the activation. */
    bool local_scope_checked;
    bool local_scope_private;
    bool stores_analyzed;
    size_t field_write_count;
    const parameter_field_write_t *field_writes;
} function_summary_set_t;

/** @brief Starts an empty set; no signature is inferred for an uncalled function. */
function_summary_set_t *
create_function_summary_set(arena_t *arena, const node_t *function, size_t parameter_count);

/** @brief Drops current signatures; arena-owned records and event snapshots remain valid. */
void reset_function_summary_set(function_summary_set_t *set);

/**
 * @brief Finds or adds a type signature; missing arguments are NULL, extras are ignored.
 * Constants/ranges lose their values, callable identities become FUNCTION, typed arrays ARRAY.
 * The six canonical nullable scalar domains retain their non-null type; others become TOP.
 * BOTTOM in any supplied argument prevents registration, including ignored extra arguments.
 */
function_summary_t *register_function_specialization(function_summary_set_t *set,
                                                     const lattice_element_t *const *args,
                                                     size_t count);

/** @brief Removes value refinements from a type; preserves BOTTOM for no normal return. */
const lattice_element_t *function_summary_type(const lattice_element_t *value);

/** @brief Find an exact or uniquely most specific covering registered domain.
 * Does not create a specialization. Sets matched_exactly only for an exact key;
 * incomparable applicable domains conservatively yield NULL.
 */
function_summary_t *find_function_specialization(function_summary_set_t *set,
                                                 const lattice_element_t *const *args,
                                                 size_t count,
                                                 bool *matched_exactly);

/** @brief True when a normalized type-only signature domain covers another canonical key.
 * Nullable domains include null and their specific non-null domain, not all scalar types.
 */
bool function_summary_type_covers(const lattice_element_t *domain, const lattice_element_t *value);

/** @brief Formats only the parameter type tuple; release with FREE_STRING(). */
string_value_t function_signature_to_string(const function_summary_t *summary);

/** @brief Proves absence of ambient mutable reads, writes and I/O; may still throw or diverge. */
bool function_summary_is_pure(const function_summary_t *summary);

/** @brief Intersection over registered signatures; an empty set proves nothing. */
uint32_t function_summary_flags(const function_summary_set_t *set);

/** @brief First complete C specialization for a labelled view; NULL if none is proven. */
const function_summary_t *select_function_c_view(const function_summary_set_t *set);
