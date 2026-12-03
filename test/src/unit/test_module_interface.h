/** @file test_module_interface.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Metadata-only consumer regressions.
 */
#pragma once
#include <stdbool.h>
bool test_module_interface_values();
bool test_module_interface_calls();
bool test_module_interface_references();
bool test_nullable_module_exports(void);
