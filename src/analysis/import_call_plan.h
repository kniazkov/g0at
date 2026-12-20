/** @file import_call_plan.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Ordinary C candidate import slots keyed by exact source sites.
 */
#ifndef GOAT_ANALYSIS_IMPORT_CALL_PLAN_H
#define GOAT_ANALYSIS_IMPORT_CALL_PLAN_H

#include "analysis/function_summary.h"
#include "analysis/module_interface.h"

enum {
    IMPORT_PLAN_MAX_SITES = 16,
    IMPORT_PLAN_MAX_ARGUMENTS = 32,
    IMPORT_PLAN_MAX_HELPER_CALLS = 16,
    IMPORT_PLAN_MAX_HELPER_DEPTH = 8
};

typedef struct {
    const node_t *site;
    const imported_function_t *target;
    string_view_t member;
    uint32_t specialization;
    size_t count;
    uint32_t effects;
    size_t indexes[IMPORT_PLAN_MAX_ARGUMENTS];
    const lattice_element_t *types[IMPORT_PLAN_MAX_ARGUMENTS];
    const lattice_element_t *result;
} import_call_site_t;

typedef struct {
    const node_t *site;        /**< Original call site. */
    const node_t *declaration; /**< Exact constant binding, not just the spelling. */
    const node_t *function;
    size_t parent; /**< Enclosing activation, or SIZE_MAX for the root. */
    size_t count;
    size_t indexes[IMPORT_PLAN_MAX_ARGUMENTS]; /**< Map helper formals to root formals. */
    size_t first_import;
    size_t import_count; /**< Imports reached by this activation and descendants. */
    const lattice_element_t *result;
} import_helper_call_t;

typedef struct {
    const function_summary_t *caller;
    size_t helper_count;
    size_t count;
    const lattice_element_t *result; /**< Exact kind agreed by every terminal path. */
    import_call_site_t sites[IMPORT_PLAN_MAX_SITES]; /**< Lexical evaluation order, branch-local. */
    import_helper_call_t *helpers;                   /**< NULL for the existing direct plan. */
} import_call_plan_t;

/** Describe a closed candidate for this exact caller signature, or return NULL.
 * All pointers are borrowed from the source or arena. This is not admission:
 * it does not imply C support, dependency readiness, or receiver validity at run time.
 */
const import_call_plan_t *plan_direct_import_calls(arena_t *arena,
                                                   const function_summary_t *caller);

/** Analyze the closure of exact same-file helpers. Does not modify admission or archives.
 * A helper body may recur in different call activations, each with its own slot range.
 */
const import_call_plan_t *plan_import_helper_graph(arena_t *arena,
                                                   const function_summary_t *caller);

#endif
