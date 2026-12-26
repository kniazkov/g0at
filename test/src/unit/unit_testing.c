/**
 * @file unit_testing.c
 * @copyright 2026 Ivan Kniazkov
 * @brief A program for running unit tests.
 */

#include "lib/files/file_system.h"
#include "lib/memory/allocate.h"
#include "lib/process/cleanup_service.h"
#include "lib/strings/string_ext.h"
#include "unit/test_c_emission.h"
#include "unit/test_c_owned_payload.h"
#include "unit/test_file_system.h"
#include "unit/test_function_proof.h"
#include "unit/test_list.h"
#include "unit/test_model.h"
#include "unit/test_native_call.h"
#include "unit/test_native_cycle_cleanup.h"
#include "unit/test_native_pipeline.h"
#include "unit/test_os_thread.h"
#include "unit/test_output.h"
#include "unit/test_stack_underflow.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief Executes the registered unit tests and reports the results.
 * @return `true` if all tests passed, `false` if any test failed.
 */
static bool unit_testing() {
    test_output_start("unit");
    int passed = 0;
    int failed = 0;
    int count = get_number_of_tests();
    const test_description_t *tests = get_tests();
    for (int i = 0; i < count; i++) {
        size_t memory_size = get_allocated_memory_size();
        bool result = tests[i].test();
        if (result) {
            size_t diff = get_allocated_memory_size() - memory_size;
            if (diff > 0) {
                FPRINTF(stderr, "Test '%s' leaked %zu bytes\n", tests[i].name, diff);
                result = false;
            }
        }
        test_output_case(result, "%s", tests[i].name);
        if (result)
            passed++;
        else
            failed++;
    }
    test_output_summary("Unit", passed, failed);
    return failed == 0;
}

/** @brief Entry point. */
int main(int argc, char **argv) {
    int cleanup_code;
    if (cleanup_service_main(argc, argv, &cleanup_code))
        return cleanup_code;
    init_unicode_locale();
    if (argc == 2 && !strcmp(argv[1], "--gc-ownership-tests"))
        return test_gc_process_ownership() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--gc-refcount-tests")) {
        size_t before = get_allocated_memory_size();
        bool success = test_checked_gc_refcounts();
        return success && get_allocated_memory_size() == before ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--gc-boundary-tests")) {
        bool success = test_gc_admission_decision() && test_gc_controlled_model_boundary();
        return success ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--gc-stats-tests"))
        return test_gc_statistics() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--gc-stats-bench"))
        return test_gc_statistics_benchmark() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--gc-pool-tests"))
        return test_gc_pool_budget() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--gc-pool-bench"))
        return test_gc_pool_benchmark() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--gc-startup-root-tests")) {
        size_t before = get_allocated_memory_size();
        bool pending = test_gc_pending_thread_callable();
        bool empty = test_gc_no_registered_threads();
        return pending && empty && get_allocated_memory_size() == before ? EXIT_SUCCESS
                                                                         : EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--gc-root-tests"))
        return test_owning_gc_roots() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--gc-release-tests")) {
        size_t before = get_allocated_memory_size();
        bool success = test_iterative_last_ref_release();
        return success && get_allocated_memory_size() == before ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--gc-mark-tests")) {
        size_t before = get_allocated_memory_size();
        bool success = test_gc_iterative_mark();
        return success && get_allocated_memory_size() == before ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--gc-sweep-tests")) {
        size_t before = get_allocated_memory_size();
        bool arrays = test_gc_sweep_array_references();
        bool functions = test_gc_sweep_fields_and_functions();
        return arrays && functions && get_allocated_memory_size() == before ? EXIT_SUCCESS
                                                                            : EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--string-builder-tests")) {
        size_t before = get_allocated_memory_size();
        bool success = test_string_builder_storage();
        return success && get_allocated_memory_size() == before ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && !strcmp(argv[1], "--file-system-tests"))
        return run_file_system_tests() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 2 && !strcmp(argv[1], "--os-thread-tests"))
        return run_os_thread_tests() ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 6 && !strcmp(argv[1], "--native-pipeline-tests"))
        return test_native_pipeline(argv[2], argv[3], argv[4], argv[5]) ? EXIT_SUCCESS
                                                                        : EXIT_FAILURE;
    if (argc == 3 && !strcmp(argv[1], "--cold-file-native-tests")) {
        size_t before = get_allocated_memory_size();
        bool success = test_cold_file_native_modes(argv[2]);
        return success && get_allocated_memory_size() == before ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 4 && !strcmp(argv[1], "--cold-module-first-call-tests"))
        return test_cold_module_first_call(argv[2], argv[3]) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 5 && !strcmp(argv[1], "--native-call-tests"))
        return test_native_calls(argv[2], argv[3], argv[4]) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 3 && !strcmp(argv[1], "--native-cycle-cleanup-tests"))
        return test_native_cycle_cleanup(argv[2]) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 3 && !strcmp(argv[1], "--emit-owned-payload-tests"))
        return write_c_owned_payload_tests(argv[2]) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 3 && !strcmp(argv[1], "--emit-c-tests"))
        return write_c_emission_tests(argv[2]) ? EXIT_SUCCESS : EXIT_FAILURE;
    if (argc == 3 && !strcmp(argv[1], "--stack-underflow-case")) {
        run_stack_underflow_case(atoi(argv[2]));
        return 0;
    }
    bool success = unit_testing();
    if (success)
        success = test_stack_underflow(argv[0]);
    if (!success) {
        exit(EXIT_FAILURE);
    }
    return 0;
}
