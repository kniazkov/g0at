/** @file print.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Convert before acquiring stdout. A missing value denotes an empty line.
 */
#pragma once
#include "model/builtin_function.h"

operation_result_t print_value(object_t *value, bool newline, thread_t *thread);
