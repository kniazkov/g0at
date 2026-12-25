/** @file native_cycle_budget.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Conservative per-outer-activation symbolic retention bound.
 */
#pragma once
#include "function_call_graph.h"

/** @brief Report-only proof over independent immutable call activations.
 * This does not establish a concrete native layout, allocation byte size or admission.
 */
void analyze_native_cycle_budgets(function_call_graph_t *graph);
