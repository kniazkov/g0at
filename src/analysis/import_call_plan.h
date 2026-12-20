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
    IMPORT_PLAN_MAX_ARGUMENTS = 32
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
    const function_summary_t *caller;
    size_t count;
    const lattice_element_t *result; /**< Exact kind agreed by every terminal path. */
    import_call_site_t sites[IMPORT_PLAN_MAX_SITES]; /**< Lexical evaluation order, branch-local. */
} import_call_plan_t;

/** Describe a closed candidate for this exact caller signature, or return NULL.
 * All pointers are borrowed from the source or arena. This is not admission:
 * it does not imply C support, dependency readiness, or receiver validity at run time.
 */
const import_call_plan_t *plan_direct_import_calls(arena_t *arena,
                                                   const function_summary_t *caller);

#endif
