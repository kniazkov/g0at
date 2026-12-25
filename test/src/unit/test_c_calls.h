/** @file test_c_calls.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Compiled static-call and binding validation tests.
 */
#pragma once
#include "codegen/source_builder.h"

bool append_c_call_tests(source_builder_t *output, source_builder_t *checks);
bool test_c_call_rejections(void);
bool test_nullable_export_order(void);
bool test_nullable_storage_proof(void);
bool test_native_ownership_proofs(void);
bool test_native_composite_ownership(void);
bool test_native_retained_ownership(void);
bool test_native_symbolic_cycles(void);
bool test_native_local_cycles(void);
bool test_native_slot_ownership(void);
