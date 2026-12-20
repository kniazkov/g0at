/** @file test_function_call_graph.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Call graph discovery, binding, components, and snapshots.
 */
#pragma once
#include <stdbool.h>

bool test_call_graph_discovery();
bool test_call_graph_recursion();
bool test_call_graph_bindings();
bool test_call_graph_limits();
bool test_receiver_independence(void);
bool test_import_call_plan(void);
