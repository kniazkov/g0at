/** @file test_c_owned_payload.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Tests and generated C fixtures for native payload lifetime emission.
 */
#pragma once
#include <stdbool.h>

bool test_c_retention_guard(void);
bool test_c_owned_payload(void);
bool write_c_owned_payload_tests(const char *filename);
