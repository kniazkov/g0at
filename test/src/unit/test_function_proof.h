/** @file test_function_proof.h
 * @copyright 2026 Ivan Kniazkov
 * @brief Tests for per-function proof metadata transport.
 */
#pragma once
#include <stdbool.h>

bool test_function_proof_images();
bool test_function_proof_modules();

bool test_cold_child_standalone();
bool test_cold_child_module();

bool test_cold_child_first_call();
bool test_cold_module_first_call(const char *root_path, const char *repository);

bool test_cold_child_argument_graph();
bool test_process_launch_argument_identity();
bool test_deferred_cold_file_entry();
bool test_public_process_creation();
bool test_public_process_start();
bool test_public_process_wait();
bool test_public_process_stop();
bool test_process_control_admission();
bool test_process_observer_roots();
bool test_process_observer_endpoint();
bool test_process_observer_dispatch();
bool test_public_process_retained_entry();
bool test_cold_file_native_modes(const char *path);

bool test_copied_goat_objects();

bool test_object_copy_never_dispatches();

bool test_retained_standalone_dispatch();

bool test_transferred_function_graph();
bool test_rejected_function_graph();

bool test_managed_argument_payloads();
bool test_external_argument_rejection();

bool test_interactive_process_origin();
