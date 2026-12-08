/** @file test_function_effects.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Capture identity, snapshots, and conservative fallback.
 */
#pragma once
#include <stdbool.h>

bool test_function_effect_captures();
bool test_function_effect_unknown();
bool test_parameter_field_writes();
