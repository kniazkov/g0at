/** @file test_process_arguments.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Argument snapshot acceptance tests.
 */
#pragma once
#include <stdbool.h>
bool test_process_argument_graph();
bool test_process_argument_snapshot_race();

bool test_copied_user_storage();

bool test_deep_user_argument_copy();
