# Copyright 2026 Ivan Kniazkov
# Distributed under the MIT license; see LICENSE.txt.

include_directories("${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_subdirectory(extension_abi)

# Standalone experiment: compile private ELF fixtures, never load production modules.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
  find_program(goat_loader_bash bash)
  find_program(goat_loader_readelf readelf)
  if(goat_loader_bash AND goat_loader_readelf)
    add_test(NAME extension.linux-loader
      COMMAND ${CMAKE_COMMAND} -E env "CC=${CMAKE_C_COMPILER}"
      ${goat_loader_bash} ${PROJECT_SOURCE_DIR}/examples/native/console/research/linux-loader/check.sh)
    set_tests_properties(extension.linux-loader PROPERTIES LABELS "integration;linux-loader" TIMEOUT 45)
  endif()
endif()

# OS observer is independent of all production process and cleanup implementations.
add_library(goat_process_watch_support STATIC support/process_watch.c)
add_executable(process_watch_testing src/support/process_watch_testing.c)
target_link_libraries(process_watch_testing PRIVATE goat_process_watch_support)

# Shared Python-to-C execution/report helpers remain test-only.
add_library(goat_language_execution_support STATIC support/language_execution.c support/module_artifact.c)
target_link_libraries(goat_language_execution_support PUBLIC goat_test_support goat_format_oracle)
target_compile_definitions(goat_language_execution_support PRIVATE GOAT_TEST_SCHEMA="${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
add_executable(loop_index_testing src/functional/loop_index_testing.c)
target_link_libraries(loop_index_testing PRIVATE goat_language_execution_support)
add_dependencies(loop_index_testing goat)
add_library(goat_module_execution_support STATIC support/module_execution.c)
target_link_libraries(goat_module_execution_support PUBLIC goat_test_support yyjson)
add_executable(module_execution_testing src/support/module_execution_testing.c)
target_link_libraries(module_execution_testing PRIVATE goat_module_execution_support)
add_dependencies(module_execution_testing module_import_execution_testing)
add_library(goat_inspect_report_support STATIC support/inspect_report.c)
target_link_libraries(goat_inspect_report_support PUBLIC goat_format_oracle goat_common)
add_executable(inspect_report_testing src/support/inspect_report_testing.c)
target_link_libraries(inspect_report_testing PRIVATE goat_inspect_report_support goat_test_support)

add_executable(frozen_samples src/support/frozen_samples_testing.c)
target_link_libraries(frozen_samples PRIVATE goat_test_support yyjson)

# Independent JSON format reference: yyjson is only the syntax/DOM substrate.
# No production module validator or canonicalizer is linked into this oracle.
add_library(goat_format_oracle STATIC support/format_json.c support/format_analysis.c
  support/format_metadata.c support/format_binary.c support/format_zip.c support/format_fixtures.c)
target_link_libraries(goat_format_oracle PUBLIC yyjson goat_zlib m)
add_executable(format_oracle_testing src/support/format_oracle_testing.c)
target_link_libraries(format_oracle_testing PRIVATE goat_format_oracle goat_test_support)
if(UNIX AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_executable(format_oracle_ubsan_testing EXCLUDE_FROM_ALL src/support/format_oracle_testing.c
    support/format_json.c support/format_analysis.c support/format_metadata.c)
  target_link_libraries(format_oracle_ubsan_testing PRIVATE yyjson goat_test_support m)
  target_compile_options(format_oracle_ubsan_testing PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
  set_property(TARGET format_oracle_ubsan_testing APPEND_STRING PROPERTY LINK_FLAGS
    " -fsanitize=undefined -fno-sanitize-recover=all")
endif()

# Independent binary/ZIP reference uses zlib primitives, never Goat format wrappers.
add_executable(format_vectors src/support/format_vectors.c)
target_link_libraries(format_vectors PRIVATE goat_format_oracle goat_common)
target_compile_definitions(format_vectors PRIVATE GOAT_FORMAT_ROOT="${PROJECT_SOURCE_DIR}")

add_executable(format_binary_testing src/support/format_binary_testing.c)
target_link_libraries(format_binary_testing PRIVATE goat_format_oracle goat_test_support)
if(UNIX AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_executable(format_binary_ubsan_testing EXCLUDE_FROM_ALL src/support/format_binary_testing.c
    support/format_json.c support/format_analysis.c support/format_metadata.c
    support/format_binary.c support/format_zip.c support/format_fixtures.c)
  target_link_libraries(format_binary_ubsan_testing PRIVATE yyjson goat_zlib goat_test_support m)
  target_compile_options(format_binary_ubsan_testing PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
  set_property(TARGET format_binary_ubsan_testing APPEND_STRING PROPERTY LINK_FLAGS
    " -fsanitize=undefined -fno-sanitize-recover=all")
endif()


# Independent exact arithmetic belongs only to the test layer, never goat_common.
add_library(goat_integer_oracle STATIC support/integer_oracle.c)
add_executable(integer_oracle_testing src/framework/integer_oracle_testing.c)
target_link_libraries(integer_oracle_testing PRIVATE goat_integer_oracle)
if(UNIX AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  # Instrument the oracle itself, not merely its caller.
  add_executable(integer_oracle_ubsan_testing EXCLUDE_FROM_ALL src/framework/integer_oracle_testing.c
    support/integer_oracle.c)
  target_compile_options(integer_oracle_ubsan_testing PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
  set_property(TARGET integer_oracle_ubsan_testing APPEND_STRING PROPERTY LINK_FLAGS
    " -fsanitize=undefined -fno-sanitize-recover=all")
endif()

add_library(goat_test_support STATIC support/scenario.c support/execution.c support/registry.c support/monotonic.c)
target_link_libraries(goat_test_support PUBLIC goat_common)
add_executable(scenario_context_testing src/framework/scenario_context_testing.c)
target_link_libraries(scenario_context_testing PRIVATE goat_test_support)

add_executable(scenario_execution_testing src/framework/scenario_execution_testing.c)
target_link_libraries(scenario_execution_testing PRIVATE goat_test_support goat_process_watch_support)

add_executable(module_schema_generator_testing src/component/module_schema_generator_testing.c)
target_link_libraries(module_schema_generator_testing PRIVATE goat_test_support)
add_dependencies(module_schema_generator_testing module_schema_generator)

add_executable(unicode_generator_testing src/component/unicode_generator_testing.c)
target_link_libraries(unicode_generator_testing PRIVATE goat_test_support)
add_dependencies(unicode_generator_testing unicode_generator)

add_executable(scenario_registry_testing src/component/scenario_registry_testing.c)
target_link_libraries(scenario_registry_testing PRIVATE goat_test_support)

# Fault hooks are compiled only into this dedicated inspector test host.
add_executable(inspect_probe_testing src/component/inspect_probe_testing.c "${PROJECT_SOURCE_DIR}/src/cli/inspect_probe.c" "${PROJECT_SOURCE_DIR}/lib/process/cleanup_service.c")
target_compile_definitions(inspect_probe_testing PRIVATE GOAT_INSPECT_PROBE_TESTING=1)
target_link_libraries(inspect_probe_testing PRIVATE core goat_validation goat_module m)

# Override the archive's VM object only in this host; production core has no probe code/API.
add_executable(gc_dispatch_testing
  src/component/gc_dispatch_testing.c src/component/gc_worker_admission_testing.c
  support/gc_admission.h support/gc_admission_testing.h support/gc_dispatch_probe.h
  "${PROJECT_SOURCE_DIR}/src/vm/vm.c")
target_include_directories(gc_dispatch_testing PRIVATE support)
target_compile_definitions(gc_dispatch_testing PRIVATE GOAT_TEST_GC_DISPATCH=1)
target_link_libraries(gc_dispatch_testing PRIVATE core goat_validation goat_module m)

file(GLOB unit_testing_exe src/unit/*.c)
message(STATUS "Found unit testing sources: ${unit_testing_exe}")
add_executable(unit_testing ${unit_testing_exe})
target_link_libraries (unit_testing core goat_validation yyjson m)

add_executable(analysis_testing src/analysis/analysis_testing.c)
target_link_libraries(analysis_testing core yyjson m)

add_executable(functional_testing src/functional/functional_testing.c)
target_link_libraries(functional_testing PRIVATE yyjson)

add_executable(module_container_testing src/component/module_container_testing.c)
target_link_libraries(module_container_testing PRIVATE goat_module)

add_executable(zip_testing src/component/zip_testing.c)
target_link_libraries(zip_testing PRIVATE goat_common yyjson)

add_executable(module_json_testing src/component/module_json_testing.c)
target_link_libraries(module_json_testing PRIVATE goat_module)

add_executable(child_process_stream_testing src/component/child_process_stream_testing.c)
target_link_libraries(child_process_stream_testing PRIVATE goat_common)

add_executable(child_process_input_testing src/component/child_process_input_testing.c)
target_link_libraries(child_process_input_testing PRIVATE goat_common)

add_executable(child_process_testing src/component/child_process_testing.c)
target_link_libraries(child_process_testing PRIVATE core m)
if(MINGW)
  set_property(TARGET child_process_testing APPEND_STRING PROPERTY LINK_FLAGS " -municode")
endif()

add_executable(cleanup_service_testing src/component/cleanup_service_testing.c)
target_link_libraries(cleanup_service_testing PRIVATE goat_common m)

add_executable(module_bytecode_testing src/component/module_bytecode_testing.c)
target_link_libraries(module_bytecode_testing PRIVATE core m)

add_executable(module_abi_testing src/component/module_abi_testing.c)
target_link_libraries(module_abi_testing PRIVATE goat_module ${CMAKE_DL_LIBS})

add_executable(module_native_testing src/component/module_native_testing.c)
target_link_libraries(module_native_testing PRIVATE goat_module ${CMAKE_DL_LIBS})

add_executable(module_library_testing src/component/module_library_testing.c)
target_link_libraries(module_library_testing PRIVATE goat_validation m)

add_executable(module_loading_testing src/component/module_loading_testing.c)
target_link_libraries(module_loading_testing PRIVATE goat_validation m)

add_executable(module_dispatch_testing src/component/module_dispatch_testing.c src/component/module_dispatch_identity_testing.c)
target_link_libraries(module_dispatch_testing PRIVATE goat_validation m)

add_executable(module_consistency_testing src/component/module_consistency_testing.c)
target_link_libraries(module_consistency_testing PRIVATE core m)

add_executable(module_validation_testing src/component/module_validation_testing.c)
target_link_libraries(module_validation_testing PRIVATE goat_validation m)

add_executable(module_writer_testing src/component/module_writer_testing.c)
target_link_libraries(module_writer_testing PRIVATE goat_validation m)

add_executable(module_writer_fault_testing src/component/module_writer_fault_testing.c)
target_link_libraries(module_writer_fault_testing PRIVATE goat_validation m)

add_executable(module_sources_testing src/component/module_sources_testing.c)
target_link_libraries(module_sources_testing PRIVATE goat_validation m)

add_executable(module_files_testing src/component/module_files_testing.c)
target_link_libraries(module_files_testing PRIVATE core m)

add_executable(module_access_testing src/component/module_access_testing.c src/unit/analysis_test_support.c)
target_link_libraries(module_access_testing PRIVATE core m)

add_executable(module_imports_testing src/component/module_imports_testing.c)
target_link_libraries(module_imports_testing PRIVATE core m)

add_executable(module_search_testing
  src/component/module_search_testing.c
  src/component/module_search_permissions.c)
target_link_libraries(module_search_testing PRIVATE goat_validation m)

add_executable(module_dependencies_testing src/component/module_dependencies_testing.c)
target_link_libraries(module_dependencies_testing PRIVATE goat_validation m)

add_executable(module_graph_testing src/component/module_graph_testing.c)
target_link_libraries(module_graph_testing PRIVATE goat_validation m)

add_executable(module_snapshot_testing src/component/module_snapshot_testing.c)
target_link_libraries(module_snapshot_testing PRIVATE goat_validation m)
add_executable(module_identity_testing src/component/module_identity_testing.c)
target_link_libraries(module_identity_testing PRIVATE goat_validation m)
add_executable(module_initialization_testing src/component/module_initialization_testing.c)
target_link_libraries(module_initialization_testing PRIVATE goat_validation m)
add_executable(module_initialization_errors_testing src/component/module_initialization_errors_testing.c)
target_link_libraries(module_initialization_errors_testing PRIVATE goat_validation m)
add_executable(module_exception_propagation_testing src/component/module_exception_propagation_testing.c)
target_link_libraries(module_exception_propagation_testing PRIVATE goat_validation m)

add_executable(module_initialization_contract_testing src/component/module_initialization_contract_testing.c)
target_link_libraries(module_initialization_contract_testing PRIVATE goat_validation m)
add_executable(module_incomplete_scopes_testing src/component/module_incomplete_scopes_testing.c)
target_link_libraries(module_incomplete_scopes_testing PRIVATE goat_validation m)
add_executable(module_failed_prototypes_testing src/component/module_failed_prototypes_testing.c)
target_link_libraries(module_failed_prototypes_testing PRIVATE goat_validation m)

if(GOAT_TEST_ALLOC_FAILURE)
  add_executable(module_memory_testing src/component/module_memory_testing.c)
  target_link_libraries(module_memory_testing PRIVATE goat_validation m)
endif()

add_executable(source_include_testing src/component/source_include_testing.c)
target_link_libraries(source_include_testing PRIVATE goat_validation m)
add_executable(module_import_execution_testing src/component/module_import_execution_testing.c)
target_link_libraries(module_import_execution_testing PRIVATE goat_validation m)
# Instrument only this acceptance executable, not production libraries. GNU ld
# and lld (including the existing MinGW targets) wrap external call sites.
set_property(TARGET module_import_execution_testing APPEND_STRING PROPERTY LINK_FLAGS
  " -Wl,--wrap=analyze,--wrap=interpret_module,--wrap=run,--wrap=run_module_file")

add_executable(module_serialization_testing src/component/module_serialization_testing.c)
target_link_libraries(module_serialization_testing PRIVATE goat_validation m)
add_library(module_thread_native_fixture SHARED src/component/module_thread_native_fixture.c)
target_include_directories(module_thread_native_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../include")
add_executable(module_thread_lifetime_testing src/component/module_thread_lifetime_testing.c)
target_link_libraries(module_thread_lifetime_testing PRIVATE goat_validation m)
foreach(target module_thread_lifetime_testing unit_testing)
  target_compile_definitions(${target} PRIVATE LIFETIME_NATIVE_PATH="$<TARGET_FILE:module_thread_native_fixture>")
  add_dependencies(${target} module_thread_native_fixture)
endforeach()

add_executable(native_toolchain_testing src/component/native_toolchain_testing.c)
target_link_libraries(native_toolchain_testing PRIVATE core m)
add_executable(native_requirements_testing src/component/native_requirements_testing.c)
target_link_libraries(native_requirements_testing PRIVATE core m)
add_executable(native_cleanup_testing src/component/native_cleanup_testing.c)
target_link_libraries(native_cleanup_testing PRIVATE core goat_validation m)
add_executable(module_native_values_testing src/component/module_native_values_testing.c)
target_link_libraries(module_native_values_testing PRIVATE goat_validation m)
add_executable(native_artifact_testing src/component/native_artifact_testing.c)
target_link_libraries(native_artifact_testing PRIVATE core m)

add_executable(process_exit_testing src/component/process_exit_testing.c)
target_link_libraries(process_exit_testing PRIVATE core goat_validation m)

add_executable(process_exit_failure_testing src/component/process_exit_testing.c "${PROJECT_SOURCE_DIR}/lib/process/process_exit.c")
target_compile_definitions(process_exit_failure_testing PRIVATE GOAT_TEST_PROCESS_EXIT_FAILURE=1)
target_link_libraries(process_exit_failure_testing PRIVATE core goat_validation m)

add_executable(process_exit_delayed_testing src/component/process_exit_testing.c "${PROJECT_SOURCE_DIR}/lib/process/process_exit.c")
target_compile_definitions(process_exit_delayed_testing PRIVATE GOAT_TEST_PROCESS_EXIT_FAILURE=2)
target_link_libraries(process_exit_delayed_testing PRIVATE core goat_validation m)

if(BUILD_TESTING)
  include("${CMAKE_CURRENT_SOURCE_DIR}/CTestLists.cmake")
endif()

add_executable(unicode_interactive_testing src/functional/unicode_interactive_testing.c
  src/functional/characters_cases.c src/functional/unicode_cases.c src/functional/interactive_cases.c)
target_link_libraries(unicode_interactive_testing PRIVATE goat_language_execution_support)
add_dependencies(unicode_interactive_testing goat)

target_compile_definitions(unicode_interactive_testing PRIVATE CHARACTER_CC="${CMAKE_C_COMPILER}" CHARACTER_ROOT="${PROJECT_SOURCE_DIR}")

add_executable(bytecode_v1_testing src/functional/bytecode_v1_testing.c)
target_link_libraries(bytecode_v1_testing PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(bytecode_v1_testing goat)

add_executable(module_json_scenarios src/functional/module_json_scenarios.c)
target_link_libraries(module_json_scenarios PRIVATE goat_language_execution_support yyjson)
add_dependencies(module_json_scenarios module_json_testing)

add_executable(module_canonical_hash_scenarios src/functional/module_canonical_hash_scenarios.c)
target_link_libraries(module_canonical_hash_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(module_canonical_hash_scenarios module_json_testing)

add_executable(zip_scenarios src/functional/zip_scenarios.c)
target_link_libraries(zip_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(zip_scenarios zip_testing)

add_executable(module_container_scenarios src/functional/module_container_scenarios.c)
target_link_libraries(module_container_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(module_container_scenarios module_container_testing)

add_executable(module_bytecode_scenarios src/functional/module_bytecode_scenarios.c)
target_link_libraries(module_bytecode_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(module_bytecode_scenarios module_bytecode_testing)

add_executable(module_abi_scenarios src/functional/module_abi_scenarios.c src/functional/module_abi_real.c)
target_link_libraries(module_abi_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(module_abi_scenarios module_abi_testing)
target_compile_definitions(module_abi_scenarios PRIVATE MIGRATION_CC="${CMAKE_C_COMPILER}" MIGRATION_ROOT="${PROJECT_SOURCE_DIR}")

add_executable(module_native_scenarios src/functional/module_native_scenarios.c)
target_link_libraries(module_native_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(module_native_scenarios module_native_testing)
target_compile_definitions(module_native_scenarios PRIVATE MIGRATION_CC="${CMAKE_C_COMPILER}")

add_executable(module_sources_scenarios src/functional/module_sources_scenarios.c)
target_link_libraries(module_sources_scenarios PRIVATE goat_language_execution_support yyjson)
add_dependencies(module_sources_scenarios module_sources_testing)

add_executable(module_files_scenarios src/functional/module_files_scenarios.c)
target_link_libraries(module_files_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(module_files_scenarios module_files_testing)

add_executable(module_imports_scenarios src/functional/module_imports_scenarios.c)
target_link_libraries(module_imports_scenarios PRIVATE goat_language_execution_support yyjson)
add_dependencies(module_imports_scenarios module_imports_testing)

add_executable(source_include_scenarios src/functional/source_include_scenarios.c)
target_link_libraries(source_include_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(source_include_scenarios source_include_testing)

add_executable(module_search_scenarios src/functional/module_search_scenarios.c)
target_link_libraries(module_search_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_search_scenarios module_search_testing)

add_executable(module_dependencies_scenarios src/functional/module_dependencies_scenarios.c)
target_link_libraries(module_dependencies_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_dependencies_scenarios module_dependencies_testing)

add_executable(module_graph_scenarios src/functional/module_graph_scenarios.c)
target_link_libraries(module_graph_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_graph_scenarios module_graph_testing)

add_executable(module_snapshot_scenarios src/functional/module_snapshot_scenarios.c support/module_snapshot_fixture.c)
target_link_libraries(module_snapshot_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_snapshot_scenarios module_snapshot_testing)

add_executable(module_identity_scenarios src/functional/module_identity_scenarios.c support/module_snapshot_fixture.c)
target_link_libraries(module_identity_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_identity_scenarios module_identity_testing)
add_executable(module_serialization_scenarios src/functional/module_serialization_scenarios.c)
target_link_libraries(module_serialization_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_serialization_scenarios module_serialization_testing)

add_executable(module_initialization_scenarios src/functional/module_initialization_scenarios.c)
target_link_libraries(module_initialization_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_initialization_scenarios module_initialization_testing module_initialization_errors_testing)
add_executable(module_initialization_contract_scenarios src/functional/module_initialization_contract_scenarios.c)
target_link_libraries(module_initialization_contract_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_initialization_contract_scenarios module_initialization_contract_testing)
add_executable(module_exception_scenarios src/functional/module_exception_scenarios.c)
target_link_libraries(module_exception_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_exception_scenarios module_exception_propagation_testing)
add_executable(module_incomplete_scopes_scenarios src/functional/module_incomplete_scopes_scenarios.c)
target_link_libraries(module_incomplete_scopes_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_incomplete_scopes_scenarios module_incomplete_scopes_testing)
add_executable(module_failed_prototypes_scenarios src/functional/module_failed_prototypes_scenarios.c)
target_link_libraries(module_failed_prototypes_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_failed_prototypes_scenarios module_failed_prototypes_testing)

add_executable(module_access_scenarios src/functional/module_access_scenarios.c)
target_link_libraries(module_access_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_access_scenarios module_access_testing)

add_executable(module_multifile_access_scenarios src/functional/module_multifile_access_scenarios.c)
target_link_libraries(module_multifile_access_scenarios PRIVATE goat_module_execution_support goat_language_execution_support yyjson)
add_dependencies(module_multifile_access_scenarios module_import_execution_testing goat)

add_executable(module_context_scenarios src/functional/module_context_scenarios.c)
target_link_libraries(module_context_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_context_scenarios module_import_execution_testing goat)
add_executable(module_function_provenance_scenarios src/functional/module_function_provenance_scenarios.c)
target_link_libraries(module_function_provenance_scenarios PRIVATE goat_module_execution_support yyjson)
add_dependencies(module_function_provenance_scenarios module_import_execution_testing)

add_executable(module_assignment_scenarios src/functional/module_assignment_scenarios.c)
target_link_libraries(module_assignment_scenarios PRIVATE goat_module_execution_support yyjson)
add_dependencies(module_assignment_scenarios module_import_execution_testing goat)

add_executable(module_import_execution_scenarios src/functional/module_import_execution_scenarios.c)
target_link_libraries(module_import_execution_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_import_execution_scenarios module_import_execution_testing)

add_executable(module_interface_scenarios src/functional/module_interface_scenarios.c)
target_link_libraries(module_interface_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_interface_scenarios module_import_execution_testing)

add_executable(module_source_diagnostics_scenarios src/functional/module_source_diagnostics_scenarios.c)
target_link_libraries(module_source_diagnostics_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_source_diagnostics_scenarios module_import_execution_testing)

add_executable(module_information_scenarios src/functional/module_information_scenarios.c)
target_link_libraries(module_information_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_information_scenarios module_json_testing module_writer_testing)

add_executable(module_dispatch_consistency_scenarios src/functional/module_dispatch_consistency_scenarios.c)
target_link_libraries(module_dispatch_consistency_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_dispatch_consistency_scenarios module_dispatch_testing module_consistency_testing goat)

add_executable(module_validation_scenarios src/functional/module_validation_scenarios.c)
target_link_libraries(module_validation_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_validation_scenarios module_validation_testing)

add_executable(module_writer_scenarios src/functional/module_writer_scenarios.c)
target_link_libraries(module_writer_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_writer_scenarios module_writer_testing module_writer_fault_testing)

add_executable(module_build_scenarios src/functional/module_build_scenarios.c)
target_link_libraries(module_build_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_build_scenarios module_import_execution_testing goat)

add_executable(module_library_scenarios src/functional/module_library_scenarios.c)
target_link_libraries(module_library_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_library_scenarios module_import_execution_testing module_library_testing)

add_executable(module_loading_scenarios src/functional/module_loading_scenarios.c src/functional/module_loading_cases.c src/functional/module_loading_lifecycle.c support/module_loading_fixture.c support/module_loading_owner.c)
target_link_libraries(module_loading_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_format_oracle goat_process_watch_support yyjson)
add_dependencies(module_loading_scenarios module_loading_testing module_import_execution_testing)

if(GOAT_TEST_ALLOC_FAILURE)
  add_executable(module_memory_scenarios src/functional/module_memory_scenarios.c)
  target_link_libraries(module_memory_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
  add_dependencies(module_memory_scenarios module_memory_testing module_snapshot_scenarios)
endif()

add_executable(module_cli_scenarios src/functional/module_cli_scenarios.c)
target_link_libraries(module_cli_scenarios PRIVATE goat_language_execution_support goat_format_oracle goat_process_watch_support yyjson)
add_dependencies(module_cli_scenarios goat goat-merge goat-inspect native_toolchain_testing)
# Actual host SDK library. This fixture contains a load sentinel, never a runtime extension.
add_library(extension_journal_fixture SHARED
  "${PROJECT_SOURCE_DIR}/examples/native/console/journal/native/entry.c"
  src/functional/module_extension_sentinel.c)
target_include_directories(extension_journal_fixture PRIVATE "${PROJECT_SOURCE_DIR}/include")
set_target_properties(extension_journal_fixture PROPERTIES PREFIX ""
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_dependencies(module_cli_scenarios extension_journal_fixture)
add_executable(module_windows_sxs_testing src/component/module_windows_sxs_testing.c src/component/module_extension_state_harness.c src/component/module_extension_delivery_platform.c)
target_link_libraries(module_windows_sxs_testing PRIVATE core goat_validation goat_module goat_format_oracle)
add_executable(module_windows_pe_testing src/component/module_windows_pe_testing.c)
target_link_libraries(module_windows_pe_testing PRIVATE goat_module goat_format_oracle)
# Real static-import fixtures from the accepted Windows SxS investigation.
# The qualifier reads these DLLs as bytes only, never LoadLibrary.
if(WIN32)
  foreach(mark IN ITEMS 1 2)
    foreach(role IN ITEMS ink badge journal)
      set(t "pe_qualification_${role}_${mark}")
      add_library("${t}" SHARED windows_isolation/fixture.c)
      target_compile_definitions("${t}" PRIVATE "ROLE_${role}=1" "MARK=${mark}")
      set_target_properties("${t}" PROPERTIES PREFIX "" OUTPUT_NAME "${role}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/PE qualification/${mark}"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/PE imports/${mark}")
    endforeach()
    target_link_libraries(pe_qualification_badge_${mark} PRIVATE pe_qualification_ink_${mark})
    target_link_libraries(pe_qualification_journal_${mark} PRIVATE pe_qualification_badge_${mark})
    add_dependencies(module_windows_pe_testing pe_qualification_journal_${mark})
    # Genuine SDK journal/extra exports over the already qualified research
    # native import chain. Same names in distinct kits, no vendor rewriting.
    foreach(role IN ITEMS journal extra)
      set(t "sxs_sdk_${role}_${mark}")
      add_library("${t}" SHARED src/component/module_windows_sxs_fixture.c)
      target_compile_definitions("${t}" PRIVATE "MARK=${mark}")
      target_link_libraries("${t}" PRIVATE pe_qualification_badge_${mark})
      set_target_properties("${t}" PROPERTIES PREFIX "" OUTPUT_NAME "${role}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS SDK/${mark}"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS imports/${mark}")
      add_dependencies(module_windows_sxs_testing "${t}")
    endforeach()
    add_custom_command(TARGET sxs_sdk_journal_${mark} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:pe_qualification_ink_${mark}>" "$<TARGET_FILE_DIR:sxs_sdk_journal_${mark}>"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:pe_qualification_badge_${mark}>" "$<TARGET_FILE_DIR:sxs_sdk_journal_${mark}>"
      VERBATIM)

  endforeach()
  # Real SDK descriptor failures; no init callback may run on rejection.
  foreach(mode RANGE 1 6)
    set(t "sxs_sdk_bad_${mode}")
    add_library("${t}" SHARED src/component/module_windows_sxs_fixture.c)
    target_compile_definitions("${t}" PRIVATE MARK=1 "GOAT_TEST_BAD_CONTRACT=${mode}")
    target_link_libraries("${t}" PRIVATE pe_qualification_badge_1)
    set_target_properties("${t}" PROPERTIES PREFIX "" OUTPUT_NAME journal
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS invalid/${mode}"
      ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS invalid imports/${mode}")
    add_dependencies(module_windows_sxs_testing "${t}")
  endforeach()
  add_library(sxs_missing_dependency SHARED windows_isolation/fixture.c)
  target_compile_definitions(sxs_missing_dependency PRIVATE ROLE_ink=1 MARK=1)
  set_target_properties(sxs_missing_dependency PROPERTIES PREFIX "" OUTPUT_NAME missing
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS invalid/7"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS invalid imports/7")
  add_library(sxs_badge_unresolved SHARED windows_isolation/fixture.c)
  target_compile_definitions(sxs_badge_unresolved PRIVATE ROLE_badge=1 MARK=1)
  target_link_libraries(sxs_badge_unresolved PRIVATE sxs_missing_dependency)
  set_target_properties(sxs_badge_unresolved PROPERTIES PREFIX "" OUTPUT_NAME badge
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS invalid/7"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS invalid imports/7")
  add_dependencies(module_windows_sxs_testing sxs_badge_unresolved)
  foreach(mode RANGE 1 5)
    foreach(role IN ITEMS journal extra)
      set(t "sxs_state_${mode}_${role}")
      add_library("${t}" SHARED src/component/module_extension_state_fixture.c)
      target_compile_definitions("${t}" PRIVATE "STATE_MODE=${mode}")
      set_target_properties("${t}" PROPERTIES PREFIX "" OUTPUT_NAME "${role}"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS state/${mode}"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/SxS state imports/${mode}")
      add_dependencies(module_windows_sxs_testing "${t}")
    endforeach()
  endforeach()
endif()
add_executable(module_linux_namespace_testing src/component/module_linux_namespace_testing.c src/component/module_extension_state_harness.c src/component/module_extension_delivery_platform.c)
target_link_libraries(module_linux_namespace_testing PRIVATE core goat_validation goat_module goat_format_oracle ${CMAKE_DL_LIBS})
add_executable(module_linux_elf_testing src/component/module_linux_elf_testing.c)
target_link_libraries(module_linux_elf_testing PRIVATE goat_module goat_format_oracle)
add_executable(module_extension_host_testing src/component/module_extension_host_testing.c)
target_link_libraries(module_extension_host_testing PRIVATE goat_validation m)
add_executable(module_extension_call_testing src/component/module_extension_call_testing.c
  src/component/module_extension_call_frozen.c)
target_link_libraries(module_extension_call_testing PRIVATE core)
add_executable(module_extension_testing src/component/module_extension_testing.c)
target_link_libraries(module_extension_testing PRIVATE goat_module goat_format_oracle)
add_dependencies(module_extension_testing extension_journal_fixture)
add_executable(module_extension_bundle_testing src/component/module_extension_bundle_testing.c
  src/component/module_extension_image_testing.c)
target_link_libraries(module_extension_bundle_testing PRIVATE core goat_validation goat_module goat_format_oracle m)
add_dependencies(module_extension_bundle_testing extension_journal_fixture)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR MINGW)
  target_compile_definitions(module_extension_testing PRIVATE GOAT_TEST_WRAP_EXTENSION_VISIT)
  target_link_options(module_extension_testing PRIVATE "-Wl,--wrap=goat_module_container_extension_visit")
endif()
if(WIN32)
  if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(extension_fixture_profile "windows-x86-mingw32")
  elseif("$ENV{MSYSTEM}" STREQUAL "UCRT64")
    set(extension_fixture_profile "windows-x86_64-ucrt64")
  else()
    set(extension_fixture_profile "windows-x86_64-mingw64")
  endif()
else()
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(extension_fixture_arch "aarch64")
  else()
    set(extension_fixture_arch "x86_64")
  endif()
  if(GOAT_LIBC_DELIVERY_FAMILY STREQUAL "musl")
    set(extension_fixture_runtime "musl")
  else()
    set(extension_fixture_runtime "gnu")
  endif()
  set(extension_fixture_profile "linux-${extension_fixture_arch}-${extension_fixture_runtime}")
endif()
target_compile_definitions(module_cli_scenarios PRIVATE
  GOAT_TEST_EXTENSION_PROFILE="${extension_fixture_profile}")


add_executable(module_inspect_scenarios src/functional/module_inspect_scenarios.c)
target_link_libraries(module_inspect_scenarios PRIVATE goat_language_execution_support goat_format_oracle goat_inspect_report_support yyjson)
add_dependencies(module_inspect_scenarios goat-inspect)

add_executable(inspect_probe_scenarios src/functional/inspect_probe_scenarios.c support/inspect_probe_fixture.c support/module_loading_owner.c)
target_link_libraries(inspect_probe_scenarios PRIVATE goat_language_execution_support goat_format_oracle goat_inspect_report_support goat_process_watch_support yyjson)
add_dependencies(inspect_probe_scenarios goat-inspect goat-merge inspect_probe_testing module_import_execution_testing)

add_executable(module_musl_scenarios src/functional/module_musl_scenarios.c)
target_link_libraries(module_musl_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_musl_scenarios goat goat-inspect goat-merge module_native_testing)

add_executable(module_delivery_requirements_scenarios src/functional/module_delivery_requirements_scenarios.c)
target_link_libraries(module_delivery_requirements_scenarios PRIVATE goat_language_execution_support goat_format_oracle yyjson)
add_dependencies(module_delivery_requirements_scenarios goat native_toolchain_testing module_native_testing)

add_executable(graph_scenarios src/functional/graph_scenarios.c support/format_svg.c)
target_link_libraries(graph_scenarios PRIVATE goat_language_execution_support)

add_executable(module_book_scenarios src/functional/module_book_scenarios.c)
target_link_libraries(module_book_scenarios PRIVATE goat_language_execution_support goat_format_oracle goat_inspect_report_support yyjson)
add_dependencies(module_book_scenarios goat goat-inspect goat-merge)

add_executable(package_scenarios src/functional/package_scenarios.c)
target_compile_definitions(package_scenarios PRIVATE EXPECTED_GOAT_VERSION="${PROJECT_VERSION}")
target_link_libraries(package_scenarios PRIVATE goat_language_execution_support)
add_dependencies(package_scenarios module_delivery_scenarios)

add_executable(module_delivery_scenarios src/functional/module_delivery_scenarios.c)
target_link_libraries(module_delivery_scenarios PRIVATE goat_language_execution_support goat_format_oracle goat_inspect_report_support yyjson)
add_dependencies(module_delivery_scenarios goat goat-inspect goat-merge)

add_executable(module_merge_scenarios src/functional/module_merge_scenarios.c
  support/merge_terminal.c support/merge_constructor.c support/merge_corpus.c
  src/support/module_merge_corpus_testing.c)
target_link_libraries(module_merge_scenarios PRIVATE goat_language_execution_support goat_format_oracle goat_inspect_report_support yyjson)
add_dependencies(module_merge_scenarios goat-merge goat-inspect)

add_executable(child_process_scenarios src/functional/child_process_scenarios.c support/module_loading_owner.c)
target_link_libraries(child_process_scenarios PRIVATE goat_language_execution_support goat_format_oracle goat_process_watch_support yyjson)
add_dependencies(child_process_scenarios child_process_testing goat)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Link the forced-fallback implementation directly, before the common archive.
  # No production environment switch or public test hook is introduced.
  add_executable(child_process_proc_fallback_testing
    src/component/child_process_testing.c
    "${PROJECT_SOURCE_DIR}/lib/process/child_process_linux.c")
  target_compile_definitions(child_process_proc_fallback_testing PRIVATE GOAT_TEST_PROC_CHILDREN_MISSING)
  target_link_libraries(child_process_proc_fallback_testing PRIVATE core m)
  add_dependencies(child_process_scenarios child_process_proc_fallback_testing)
endif()


add_executable(cleanup_service_scenarios src/functional/cleanup_service_scenarios.c support/module_loading_owner.c)
target_link_libraries(cleanup_service_scenarios PRIVATE goat_language_execution_support goat_process_watch_support yyjson)
add_dependencies(cleanup_service_scenarios cleanup_service_testing)

add_executable(process_exit_scenarios src/functional/process_exit_scenarios.c)
target_link_libraries(process_exit_scenarios PRIVATE goat_language_execution_support goat_process_watch_support)
add_dependencies(process_exit_scenarios process_exit_testing process_exit_failure_testing process_exit_delayed_testing)

add_executable(module_exit_scenarios src/functional/module_exit_scenarios.c)
target_link_libraries(module_exit_scenarios PRIVATE goat_module_execution_support goat_language_execution_support yyjson)
add_dependencies(module_exit_scenarios module_import_execution_testing goat)

add_executable(module_threads_scenarios src/functional/module_threads_scenarios.c support/module_threads_special.c support/module_loading_owner.c)
target_link_libraries(module_threads_scenarios PRIVATE goat_module_execution_support goat_language_execution_support goat_process_watch_support yyjson)
add_dependencies(module_threads_scenarios module_import_execution_testing goat module_thread_lifetime_testing)

add_executable(native_requirements_scenarios src/functional/native_requirements_scenarios.c)
target_link_libraries(native_requirements_scenarios PRIVATE goat_language_execution_support yyjson)
add_dependencies(native_requirements_scenarios native_requirements_testing)

add_executable(native_toolchains_scenarios src/functional/native_toolchains_scenarios.c)
target_link_libraries(native_toolchains_scenarios PRIVATE goat_language_execution_support)
add_dependencies(native_toolchains_scenarios native_toolchain_testing)

add_executable(native_artifact_scenarios src/functional/native_artifact_scenarios.c)
target_link_libraries(native_artifact_scenarios PRIVATE goat_language_execution_support yyjson)
add_dependencies(native_artifact_scenarios native_artifact_testing)

add_executable(native_integrity_scenarios src/functional/native_integrity_scenarios.c)
target_link_libraries(native_integrity_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(native_integrity_scenarios goat)

add_executable(native_cleanup_scenarios src/functional/native_cleanup_scenarios.c support/module_loading_owner.c)
target_link_libraries(native_cleanup_scenarios PRIVATE goat_language_execution_support goat_process_watch_support yyjson)
add_dependencies(native_cleanup_scenarios native_cleanup_testing)

add_executable(native_exit_scenarios src/functional/native_exit_scenarios.c)
target_link_libraries(native_exit_scenarios PRIVATE goat_language_execution_support yyjson)
add_dependencies(native_exit_scenarios module_dispatch_testing)

add_executable(module_native_values_scenarios src/functional/module_native_values_scenarios.c)
target_link_libraries(module_native_values_scenarios PRIVATE goat_language_execution_support goat_format_oracle)
add_dependencies(module_native_values_scenarios module_import_execution_testing module_native_values_testing)

# Actual manifest runner policies are test-only and shared with their self-checks.
add_library(goat_native_runner_policy STATIC support/native_runner_policy.c)
target_link_libraries(goat_native_runner_policy PUBLIC yyjson)
add_executable(native_runner_policy_testing src/support/native_runner_policy_testing.c)
target_link_libraries(native_runner_policy_testing PRIVATE goat_native_runner_policy goat_language_execution_support)
add_executable(native_runner_testing src/functional/native_runner_testing.c)
target_link_libraries(native_runner_testing PRIVATE goat_native_runner_policy goat_language_execution_support)
add_dependencies(native_runner_testing goat native_runner_policy_testing)

# Access/libm retain independent frozen inputs and generated adapter hosts.
add_executable(native_access_scenarios src/functional/native_access_scenarios.c)
target_link_libraries(native_access_scenarios PRIVATE goat_language_execution_support)
add_dependencies(native_access_scenarios goat)
add_executable(native_libm_scenarios src/functional/native_libm_scenarios.c)
target_link_libraries(native_libm_scenarios PRIVATE goat_language_execution_support yyjson)
add_dependencies(native_libm_scenarios goat)
add_dependencies(native_runner_testing native_access_scenarios native_libm_scenarios)

# Native strings: frozen original sources, ABI/lifetime and method-error checks.
add_executable(native_runtime_strings_scenarios src/functional/native_runtime_strings_scenarios.c)
target_link_libraries(native_runtime_strings_scenarios PRIVATE goat_language_execution_support)
add_dependencies(native_runtime_strings_scenarios goat)
add_executable(native_string_method_scenarios src/functional/native_string_method_scenarios.c)
target_link_libraries(native_string_method_scenarios PRIVATE goat_language_execution_support goat_native_runner_policy)
add_dependencies(native_string_method_scenarios goat)
add_dependencies(native_runner_testing native_runtime_strings_scenarios native_string_method_scenarios)

# Compare native saturation against independently computed results.
add_executable(native_saturation_scenarios src/functional/native_saturation_scenarios.c)
target_link_libraries(native_saturation_scenarios PRIVATE goat_language_execution_support goat_integer_oracle goat_native_runner_policy yyjson)
add_dependencies(native_saturation_scenarios goat)
add_dependencies(native_runner_testing native_saturation_scenarios)

# Run timing measurements separately from Debug and Release correctness checks.
add_executable(native_performance_scenarios src/functional/native_performance_scenarios.c)
target_link_libraries(native_performance_scenarios PRIVATE goat_language_execution_support goat_native_runner_policy yyjson)
add_dependencies(native_performance_scenarios goat)
find_package(Threads REQUIRED)
add_executable(timed_execution_testing src/support/timed_execution_testing.c)
target_link_libraries(timed_execution_testing PRIVATE goat_test_support goat_process_watch_support Threads::Threads)

# Building the existing correctness-suite entry targets must build every runner
# selected by their labels, even when callers use an explicit target list.
add_dependencies(scenario_execution_testing timed_execution_testing)
add_dependencies(native_runner_testing native_performance_scenarios timed_execution_testing)

# Publication is shared by all user-facing build scripts on Linux and Windows.
add_test(NAME integration.build_publication
  COMMAND "${CMAKE_COMMAND}"
    "-DPUBLISH=${CMAKE_SOURCE_DIR}/scripts/publish_tools.cmake"
    "-DWORK=${CMAKE_BINARY_DIR}/test/build-publication"
    "-Dgoat=$<TARGET_FILE:goat>"
    "-Dgoat-inspect=$<TARGET_FILE:goat-inspect>"
    "-Dgoat-merge=$<TARGET_FILE:goat-merge>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/publish_tools.cmake")
set_tests_properties(integration.build_publication PROPERTIES
  LABELS "integration;build-publication" TIMEOUT 60)

add_test(NAME integration.unified_gbin
  COMMAND "${CMAKE_COMMAND}"
    "-DGOAT=$<TARGET_FILE:goat>"
    "-DINSPECT=$<TARGET_FILE:goat-inspect>"
    "-DMERGE=$<TARGET_FILE:goat-merge>"
    "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/unified-gbin"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/unified_gbin.cmake")
set_tests_properties(integration.unified_gbin PROPERTIES LABELS "integration;module" TIMEOUT 60)

# Shared operator machinery is exercised without enabling operator opcodes.
add_executable(operator_dispatch_testing src/component/operator_dispatch_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_dispatch_testing PRIVATE goat_validation m)

# Exercise static analysis of overloaded operators.
add_executable(operator_analysis_testing src/component/operator_analysis_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_analysis_testing PRIVATE goat_validation m)

# Real arithmetic opcodes dispatch to functions, with Release-safe checks.
add_executable(operator_arithmetic_testing src/component/operator_arithmetic_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_arithmetic_testing PRIVATE goat_validation m)

# Strict Boolean comparison/negation dispatch and absence-only fallback.
add_executable(operator_comparison_testing src/component/operator_comparison_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_comparison_testing PRIVATE goat_validation m)

# Early logical selection, eager overloaded RHS and strict Boolean results.
add_executable(operator_logical_testing src/component/operator_logical_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_logical_testing PRIVATE goat_validation m)

# Late index getter/setter selection, ordered actual arguments and retained RHS.
add_executable(operator_index_testing src/component/operator_index_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_index_testing PRIVATE goat_validation m)

# Retained targets, early checks and compound/update writeback.
add_executable(operator_update_testing src/component/operator_update_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_update_testing PRIVATE goat_validation m)

# Callable user objects: late handler selection and retained callee.
add_executable(operator_call_testing src/component/operator_call_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(operator_call_testing PRIVATE goat_validation m)

add_executable(vm_frame_testing src/component/vm_frame_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(vm_frame_testing PRIVATE goat_validation m)

add_executable(native_operator_testing src/functional/native_operator_testing.c)
target_link_libraries(native_operator_testing PRIVATE goat_language_execution_support)
add_dependencies(native_operator_testing goat)

add_executable(module_operator_scenarios src/functional/module_operator_scenarios.c)
target_link_libraries(module_operator_scenarios PRIVATE goat_language_execution_support)
add_dependencies(module_operator_scenarios goat)

add_executable(init_snapshot_testing src/component/init_snapshot_testing.c)
target_link_libraries(init_snapshot_testing PRIVATE goat_validation m)

# Separate shared adapter exercises the real scalar v2 loader and CALL path.
add_library(gc_scalar_native_fixture SHARED src/component/gc_scalar_native_fixture.c)
target_compile_definitions(gc_scalar_native_fixture PRIVATE GOAT_NATIVE_BUILD)
set_target_properties(gc_scalar_native_fixture PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_executable(gc_scalar_native_testing src/component/gc_scalar_native_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(gc_scalar_native_testing PRIVATE goat_validation gc_scalar_native_fixture m)

add_executable(gc_protocol_testing src/component/gc_protocol_testing.c)
target_link_libraries(gc_protocol_testing PRIVATE core m)

add_executable(gc_runtime_testing src/component/gc_runtime_testing.c src/unit/analysis_test_support.c)
target_link_libraries(gc_runtime_testing PRIVATE goat_validation m)

add_executable(gc_io_testing src/component/gc_io_testing.c src/unit/analysis_test_support.c)
target_link_libraries(gc_io_testing PRIVATE goat_validation m)

add_executable(gc_module_initialization_testing src/component/gc_module_initialization_testing.c)
target_link_libraries(gc_module_initialization_testing PRIVATE goat_validation m)

add_executable(gc_acceptance_testing src/component/gc_acceptance_testing.c src/unit/analysis_test_support.c)
target_link_libraries(gc_acceptance_testing PRIVATE goat_validation m)

# Build exactly the runners needed by ctest -L gc-acceptance, including the
# separately loaded scalar-v2 adapter via gc_scalar_native_testing's dependency.
add_custom_target(gc_acceptance_runners DEPENDS
  gc_acceptance_testing gc_dispatch_testing gc_protocol_testing gc_runtime_testing
  gc_scalar_native_testing gc_io_testing gc_module_initialization_testing
  vm_frame_testing init_snapshot_testing module_thread_lifetime_testing unit_testing)

add_executable(gc_policy_testing src/component/gc_policy_testing.c src/unit/analysis_test_support.c)
target_link_libraries(gc_policy_testing PRIVATE goat_validation m)
add_dependencies(gc_acceptance_runners gc_policy_testing)

# Compile the real CLI sources with observational run wrappers; production stays unchanged.
add_executable(gc_cli_testing src/component/gc_cli_testing.c
  src/component/gc_cli_launcher.c src/component/gc_cli_module.c src/component/gc_cli_stats.c)
target_link_libraries(gc_cli_testing PRIVATE goat_validation m)
add_dependencies(gc_acceptance_runners gc_cli_testing)
add_dependencies(gc_cli_testing goat)

if(GOAT_TEST_ALLOC_FAILURE)
  add_executable(gc_oom_testing src/component/gc_oom_testing.c)
  target_link_libraries(gc_oom_testing PRIVATE goat_validation m)
  # Existing explicit Linux/Windows fault-build target must build the new runner.
  add_dependencies(module_memory_scenarios gc_oom_testing)
endif()

if(GOAT_TEST_ALLOC_FAILURE)
  add_executable(gc_oom_no_watchdog_testing src/component/gc_oom_testing.c
    "${PROJECT_SOURCE_DIR}/lib/process/process_exit.c")
  target_compile_definitions(gc_oom_no_watchdog_testing PRIVATE GOAT_TEST_PROCESS_EXIT_FAILURE=1)
  target_link_libraries(gc_oom_no_watchdog_testing PRIVATE goat_validation m)
  add_dependencies(module_memory_scenarios gc_oom_no_watchdog_testing)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(child_control_testing src/component/child_control_testing.c
    "${PROJECT_SOURCE_DIR}/lib/process/child_process_linux.c")
  target_compile_definitions(child_control_testing PRIVATE GOAT_TEST_CHILD_CONTROL)
  target_link_libraries(child_control_testing PRIVATE core m)
  add_dependencies(child_process_scenarios child_control_testing)
endif()

# Observation fixtures are part of the child-control acceptance label.
add_dependencies(child_process_scenarios cleanup_service_testing)

# Compact storage is independent of the VM object model.
add_executable(byte_buffer_testing src/component/byte_buffer_testing.c)
target_link_libraries(byte_buffer_testing PRIVATE goat_common)
add_test(NAME core.byte_buffer COMMAND byte_buffer_testing)
set_tests_properties(core.byte_buffer PROPERTIES LABELS "core;byte-array" TIMEOUT 30)
add_dependencies(unit_testing byte_buffer_testing)

add_executable(byte_array_testing src/component/byte_array_testing.c)
target_link_libraries(byte_array_testing PRIVATE core)
add_dependencies(unit_testing byte_array_testing)
add_test(NAME core.byte_array COMMAND byte_array_testing)
set_tests_properties(core.byte_array PROPERTIES LABELS "core;byte-array" TIMEOUT 30)

add_test(NAME native.byte_array COMMAND "${CMAKE_COMMAND}"
  -DGOAT=$<TARGET_FILE:goat> -DDATA=${CMAKE_CURRENT_SOURCE_DIR}/data/functional
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/byte-array-modes
  -P "${CMAKE_CURRENT_SOURCE_DIR}/byte_array_modes.cmake")
set_tests_properties(native.byte_array PROPERTIES LABELS "native;byte-array" TIMEOUT 180)

add_executable(byte_literal_testing src/component/byte_literal_testing.c src/unit/analysis_test_support.c)
target_link_libraries(byte_literal_testing PRIVATE core)
add_dependencies(unit_testing byte_literal_testing)
add_test(NAME core.byte_literal COMMAND byte_literal_testing)
set_tests_properties(core.byte_literal PROPERTIES LABELS "core;byte-array" TIMEOUT 30)

add_executable(byte_image_testing src/component/byte_image_testing.c)
target_link_libraries(byte_image_testing PRIVATE core)
add_dependencies(unit_testing byte_image_testing)
add_test(NAME core.byte_image COMMAND byte_image_testing)
set_tests_properties(core.byte_image PROPERTIES LABELS "core;byte-array" TIMEOUT 30)

add_executable(byte_lattice_testing src/component/byte_lattice_testing.c)
target_link_libraries(byte_lattice_testing PRIVATE core)
add_dependencies(unit_testing byte_lattice_testing)
add_test(NAME core.byte_lattice COMMAND byte_lattice_testing)
set_tests_properties(core.byte_lattice PROPERTIES LABELS "core;byte-array;analysis" TIMEOUT 30)

add_test(NAME integration.byte_array_modules COMMAND "${CMAKE_COMMAND}"
  -DGOAT=$<TARGET_FILE:goat> -DINSPECT=$<TARGET_FILE:goat-inspect> -DMERGE=$<TARGET_FILE:goat-merge>
  -DDATA=${CMAKE_CURRENT_SOURCE_DIR}/data/byte-array-modules
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/byte-array-modules
  -P "${CMAKE_CURRENT_SOURCE_DIR}/byte_array_modules.cmake")
set_tests_properties(integration.byte_array_modules PROPERTIES LABELS "integration;byte-array" TIMEOUT 180)

add_executable(resource_finalization_testing src/component/resource_finalization_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(resource_finalization_testing PRIVATE goat_validation m)
add_dependencies(unit_testing resource_finalization_testing)
foreach(path decref return exception cycle shutdown)
  add_test(NAME core.resource_finalization.${path} COMMAND resource_finalization_testing ${path})
  set_tests_properties(core.resource_finalization.${path} PROPERTIES
    LABELS "core;resource-finalization" TIMEOUT 30)
endforeach()

add_executable(byte_array_concurrency_testing src/component/byte_array_concurrency_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(byte_array_concurrency_testing PRIVATE core m)
add_dependencies(unit_testing byte_array_concurrency_testing)
foreach(mode fill resize pair self vm)
  add_test(NAME core.byte_array_concurrency.${mode} COMMAND byte_array_concurrency_testing ${mode})
  set_tests_properties(core.byte_array_concurrency.${mode} PROPERTIES
    LABELS "core;byte-array;byte-array-concurrency" TIMEOUT 60)
endforeach()

add_executable(resource_cleanup_testing src/component/resource_cleanup_testing.c)
target_link_libraries(resource_cleanup_testing PRIVATE goat_common)
add_dependencies(unit_testing resource_cleanup_testing)
foreach(mode ownership errors arrivals parallel)
  add_test(NAME core.resource_cleanup.${mode} COMMAND "${CMAKE_COMMAND}"
    -DPROGRAM=$<TARGET_FILE:resource_cleanup_testing> -DMODE=${mode}
    -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
  set_tests_properties(core.resource_cleanup.${mode} PROPERTIES
    LABELS "core;resource-cleanup" TIMEOUT 30)
endforeach()

add_executable(resource_control_testing src/component/resource_control_testing.c)
target_link_libraries(resource_control_testing PRIVATE goat_common)
add_dependencies(unit_testing resource_control_testing)
foreach(mode lifetime operation race active_close)
  add_test(NAME core.resource_control.${mode} COMMAND "${CMAKE_COMMAND}"
    -DPROGRAM=$<TARGET_FILE:resource_control_testing> -DMODE=${mode}
    -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
  set_tests_properties(core.resource_control.${mode} PROPERTIES
    LABELS "core;resource-control" TIMEOUT 30)
endforeach()

add_executable(resource_boundary_testing src/component/resource_boundary_testing.c
  src/component/resource_module_test_support.c
  src/unit/analysis_test_support.c)
target_link_libraries(resource_boundary_testing PRIVATE goat_validation m)
add_dependencies(unit_testing resource_boundary_testing)
foreach(policy forced manual passive)
  foreach(mode return nested retained external explicit exception finally uncaught method operation)
    add_test(NAME core.resource_boundary.${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=${policy}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_boundary.${mode}.${policy} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()

add_executable(resource_native_failure_testing src/component/resource_native_failure_testing.c
  src/unit/analysis_test_support.c)
target_link_libraries(resource_native_failure_testing PRIVATE goat_validation m)
add_dependencies(unit_testing resource_native_failure_testing)
foreach(ownership local owner operation)
  foreach(mode failed exception cancel cancel-backend)
    add_test(NAME core.resource_boundary.failure.${ownership}.${mode} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_native_failure_testing> -DMODE=${ownership}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_boundary.failure.${ownership}.${mode} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()

foreach(policy forced manual)
  foreach(mode
    return
    method
    operation
    retained
    external
    exception
    uncaught
    direct-exception
    direct-uncaught
  )
    add_test(NAME core.resource_boundary.pending.${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=pending-${policy}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_boundary.pending.${mode}.${policy} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()
foreach(mode
  alias
  substring
  copy
  failure
  retry
  host-exception
  host-bad-status
  division-zero
  fallback-array
  fallback-method
)
  add_test(NAME core.resource_boundary.scalar.${mode}
    COMMAND gc_scalar_native_testing "$<TARGET_FILE:gc_scalar_native_fixture>" ${mode} 0 runtime-resources)
  set_tests_properties(core.resource_boundary.scalar.${mode} PROPERTIES
    LABELS "core;resource-boundary" TIMEOUT 30)
endforeach()

foreach(mode failed exception cancel cancel-backend)
  add_test(NAME core.resource_boundary.pending.failure.${mode} COMMAND "${CMAKE_COMMAND}"
    -DPROGRAM=$<TARGET_FILE:resource_native_failure_testing> -DMODE=pending-local-${mode}
    -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
  set_tests_properties(core.resource_boundary.pending.failure.${mode} PROPERTIES
    LABELS "core;resource-boundary" TIMEOUT 30)
endforeach()

foreach(policy forced manual passive)
  foreach(mode return exception argument argument-exception external operation explicit)
    add_test(NAME core.resource_boundary.startup.${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=startup-${policy}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_boundary.startup.${mode}.${policy} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
  foreach(mode return exception)
    add_test(NAME core.resource_boundary.startup.function.${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=startup-function-${policy}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_boundary.startup.function.${mode}.${policy} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()

add_executable(resource_reentry_testing src/component/resource_reentry_testing.c)
target_link_libraries(resource_reentry_testing PRIVATE goat_validation m)
add_dependencies(unit_testing resource_reentry_testing)
foreach(policy forced manual passive)
  foreach(mode return exception)
    add_test(NAME core.resource_reentry.${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_reentry_testing> -DMODE=${policy}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_reentry.${mode}.${policy} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()

foreach(policy forced manual passive)
  foreach(mode
    return
    nested
    retained
    external
    explicit
    exception
    finally
    uncaught
    operation
    method
  )
    add_test(NAME core.resource_callback.${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=callback-${policy}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_callback.${mode}.${policy} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()

foreach(backend "" "callback-")
  foreach(policy forced manual passive)
    foreach(mode
      return
      nested
      retained
      external
      explicit
      exception
      finally
      uncaught
      operation
      method
    )
      add_test(NAME core.resource_module_entry.${backend}${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
        -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=module-${backend}${policy}-${mode}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
      set_tests_properties(core.resource_module_entry.${backend}${mode}.${policy} PROPERTIES
        LABELS "core;resource-boundary" TIMEOUT 30)
    endforeach()
  endforeach()
endforeach()

add_test(NAME core.resource_module_entry.host COMMAND "${CMAKE_COMMAND}"
  -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=module-host
  -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
set_tests_properties(core.resource_module_entry.host PROPERTIES LABELS "core;resource-boundary" TIMEOUT 30)

add_executable(module_initializer_pause_testing src/component/module_initializer_pause_testing.c
  src/component/resource_module_test_support.c)
target_link_libraries(module_initializer_pause_testing PRIVATE goat_validation m)
add_dependencies(unit_testing module_initializer_pause_testing)
foreach(mode observer-success observer-failure initializer-success initializer-failure)
  add_test(NAME core.module_initializer_pause.${mode} COMMAND "${CMAKE_COMMAND}"
    -DPROGRAM=$<TARGET_FILE:module_initializer_pause_testing> -DMODE=${mode}
    -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
  set_tests_properties(core.module_initializer_pause.${mode} PROPERTIES LABELS "core;resource-boundary" TIMEOUT 30)
endforeach()

foreach(backend "" "callback-")
  foreach(policy forced manual passive)
    foreach(mode
      return
      nested
      retained
      external
      explicit
      exception
      finally
      uncaught
      operation
      method
      snapshot
      pending-return
      pending-throw
    )
      add_test(NAME core.resource_initializer.${backend}${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
        -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=initializer-${backend}${policy}-${mode}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
      set_tests_properties(core.resource_initializer.${backend}${mode}.${policy} PROPERTIES
        LABELS "core;resource-boundary" TIMEOUT 30)
    endforeach()
  endforeach()
endforeach()

# Exercise constructors and operators directly and through the host callback.
foreach(prefix "" "module-" "initializer-")
  foreach(backend "" "callback-")
    foreach(policy forced manual passive)
      foreach(mode
        constructor-exception
        constructor-discard
        constructor-operation
        constructor-external
        snapshot
        operator-return
        operator-exception
        operator-retained
        operator-external
        operator-operation
        operator-explicit
        operator-bool
        operator-invalid
        operator-discard
        operator-unary
        operator-negated
      )
        # The initializer snapshot matrix is already registered above.
        if(prefix STREQUAL "initializer-" AND mode STREQUAL "snapshot")
          continue()
        endif()
        add_test(NAME core.resource_operator.${prefix}${backend}${mode}.${policy}
          COMMAND "${CMAKE_COMMAND}" -DPROGRAM=$<TARGET_FILE:resource_boundary_testing>
          -DMODE=${prefix}${backend}${policy}-${mode}
          -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
        set_tests_properties(core.resource_operator.${prefix}${backend}${mode}.${policy}
          PROPERTIES LABELS "core;resource-boundary" TIMEOUT 30)
      endforeach()
    endforeach()
  endforeach()
endforeach()

foreach(policy forced manual passive)
  foreach(mode return exception)
    add_test(NAME core.resource_reentry.operator-${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_reentry_testing> -DMODE=${policy}-operator-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_reentry.operator-${mode}.${policy} PROPERTIES
      LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()

add_test(NAME core.resource_module_entry.host-indirect COMMAND "${CMAKE_COMMAND}"
  -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=module-host-indirect
  -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
set_tests_properties(core.resource_module_entry.host-indirect PROPERTIES
  LABELS "core;resource-boundary" TIMEOUT 30)

foreach(policy forced manual passive)
  foreach(mode
    return
    nested
    retained
    external
    explicit
    exception
    finally
    uncaught
    operation
    method
    snapshot
    pending-return
    pending-throw
  )
    add_test(NAME core.resource_import.${mode}.${policy} COMMAND "${CMAKE_COMMAND}"
      -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=import-initializer-${policy}-${mode}
      -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
    set_tests_properties(core.resource_import.${mode}.${policy} PROPERTIES LABELS "core;resource-boundary" TIMEOUT 30)
  endforeach()
endforeach()

add_executable(resource_lifecycle_testing src/component/resource_lifecycle_testing.c)
target_link_libraries(resource_lifecycle_testing PRIVATE goat_validation m)
add_dependencies(unit_testing resource_lifecycle_testing)
add_test(NAME core.resource_lifecycle.interactive COMMAND resource_lifecycle_testing interactive)
set_tests_properties(core.resource_lifecycle.interactive PROPERTIES LABELS "core;resource-boundary" TIMEOUT 30)
foreach(phase sweep shutdown)
  foreach(order forward reverse)
    foreach(claim automatic explicit-lower explicit-wrapper)
      foreach(errors success flush-error close-error flush-error-close-error)
        foreach(lower rooted unreachable)
          set(mode "${phase}-${order}-${claim}-${errors}-${lower}")
          add_test(NAME core.resource_lifecycle.${mode} COMMAND "${CMAKE_COMMAND}"
            -DPROGRAM=$<TARGET_FILE:resource_lifecycle_testing> -DMODE=${mode}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
          set_tests_properties(core.resource_lifecycle.${mode} PROPERTIES LABELS "core;resource-boundary" TIMEOUT 30)
        endforeach()
      endforeach()
    endforeach()
  endforeach()
endforeach()
foreach(policy forced manual)
  add_test(NAME core.resource_lifecycle.worker.${policy} COMMAND "${CMAKE_COMMAND}"
    -DPROGRAM=$<TARGET_FILE:resource_boundary_testing> -DMODE=${policy}-sweep
    -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
  set_tests_properties(core.resource_lifecycle.worker.${policy} PROPERTIES LABELS "core;resource-boundary" TIMEOUT 30)
endforeach()

add_library(standard_input_fixture OBJECT ../src/model/standard_stream.c)
target_compile_definitions(standard_input_fixture PRIVATE read_standard_stream=paused_standard_read)
target_link_libraries(standard_input_fixture PRIVATE core)
add_executable(stream_contract_testing src/component/stream_contract_testing.c src/unit/analysis_test_support.c
  $<TARGET_OBJECTS:standard_input_fixture>)
target_link_libraries(stream_contract_testing PRIVATE goat_validation m)
add_dependencies(unit_testing stream_contract_testing)
add_test(NAME core.stream_contract COMMAND "${CMAKE_COMMAND}"
  -DPROGRAM=$<TARGET_FILE:stream_contract_testing>
  -DMODE=${CMAKE_CURRENT_SOURCE_DIR}/data/streams/contracts.goat
  -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
set_tests_properties(core.stream_contract PROPERTIES LABELS "core;resource-control" TIMEOUT 30)

add_library(console_io_fixture OBJECT ../lib/files/standard_stream_backend.c)
target_compile_definitions(console_io_fixture PRIVATE get_console_io=simulated_console)
target_link_libraries(console_io_fixture PRIVATE goat_common)
add_executable(console_io_testing src/component/console_io_testing.c $<TARGET_OBJECTS:console_io_fixture>)
target_link_libraries(console_io_testing PRIVATE goat_validation m)
add_dependencies(unit_testing console_io_testing)
add_test(NAME core.console_io COMMAND console_io_testing)
set_tests_properties(core.console_io PROPERTIES LABELS "core;integration;file-system" TIMEOUT 30)

add_executable(standard_stream_backend_testing src/component/standard_stream_backend_testing.c)
target_link_libraries(standard_stream_backend_testing PRIVATE goat_common)
add_dependencies(unit_testing standard_stream_backend_testing)
add_test(NAME core.standard_stream_backend COMMAND standard_stream_backend_testing)
set_tests_properties(core.standard_stream_backend PROPERTIES LABELS "core;integration;file-system" TIMEOUT 30)

# Compile the cursor observation seam only into this isolated Windows host.
# The ordinary goat_common archive has no diagnostic callback or state.
if(WIN32)
  add_library(standard_disk_cursor_fixture OBJECT ../lib/files/file_backend.c)
  target_compile_definitions(standard_disk_cursor_fixture PRIVATE GOAT_TEST_STANDARD_DISK_CURSOR)
  target_link_libraries(standard_disk_cursor_fixture PRIVATE goat_common)
  add_executable(standard_disk_cursor_testing src/component/standard_disk_cursor_testing.c
    $<TARGET_OBJECTS:standard_disk_cursor_fixture>)
  target_link_libraries(standard_disk_cursor_testing PRIVATE goat_common)
  add_dependencies(unit_testing standard_disk_cursor_testing)
  add_test(NAME core.standard_disk_cursor COMMAND standard_disk_cursor_testing)
  set_tests_properties(core.standard_disk_cursor PROPERTIES LABELS "core;file-system"
    TIMEOUT 90 RUN_SERIAL TRUE)
endif()

add_executable(file_open_arguments_testing src/component/file_open_arguments_testing.c)
target_link_libraries(file_open_arguments_testing PRIVATE core)
add_dependencies(unit_testing file_open_arguments_testing)
add_test(NAME core.file_open_arguments COMMAND file_open_arguments_testing)
set_tests_properties(core.file_open_arguments PROPERTIES LABELS "core;integration;file-system" TIMEOUT 30)

add_test(NAME integration.qrcode COMMAND "${CMAKE_COMMAND}"
  -DGOAT=$<TARGET_FILE:goat> -DEXAMPLE=${PROJECT_SOURCE_DIR}/example/qrcode
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/qrcode -P "${CMAKE_CURRENT_SOURCE_DIR}/qrcode.cmake")
set_tests_properties(integration.qrcode PROPERTIES LABELS "integration;cli" TIMEOUT 240)

add_test(NAME integration.interpreter_version COMMAND "${CMAKE_COMMAND}"
  -DGOAT=$<TARGET_FILE:goat> -DEXPECTED=${PROJECT_VERSION}
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/interpreter-version -P "${CMAKE_CURRENT_SOURCE_DIR}/interpreter_version.cmake")
set_tests_properties(integration.interpreter_version PROPERTIES LABELS "integration;cli" TIMEOUT 60)

add_test(NAME integration.script_arguments COMMAND "${CMAKE_COMMAND}"
  -DGOAT=$<TARGET_FILE:goat> -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/data/script_arguments/main.goat
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/script-arguments -P "${CMAKE_CURRENT_SOURCE_DIR}/script_arguments.cmake")
set_tests_properties(integration.script_arguments PROPERTIES LABELS "integration;cli" TIMEOUT 60)

add_test(NAME integration.standard_stream COMMAND "${CMAKE_COMMAND}"
  -DGOAT=$<TARGET_FILE:goat> -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/data/streams/standard.goat
  -DCHANNELS=${CMAKE_CURRENT_SOURCE_DIR}/data/streams/standard_channels.goat
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/standard-stream -P "${CMAKE_CURRENT_SOURCE_DIR}/standard_stream.cmake")
set_tests_properties(integration.standard_stream PROPERTIES LABELS "integration;file-system" TIMEOUT 30)

add_test(NAME integration.file_stream COMMAND "${CMAKE_COMMAND}"
  -DGOAT=$<TARGET_FILE:goat> -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/data/streams/file.goat
  -DEXAMPLE=${PROJECT_SOURCE_DIR}/docs/book/examples/13-streams.goat
  -DWORK=${CMAKE_CURRENT_BINARY_DIR}/file-stream -P "${CMAKE_CURRENT_SOURCE_DIR}/file_stream.cmake")
set_tests_properties(integration.file_stream PROPERTIES LABELS "integration;file-system" TIMEOUT 30)

# Observe native closes from the real stream implementation in this executable only.
add_library(file_stream_lifetime_fixture OBJECT ../src/model/file_stream.c)
target_compile_definitions(file_stream_lifetime_fixture PRIVATE close_file_backend=observed_file_close)
target_link_libraries(file_stream_lifetime_fixture PRIVATE core)
add_executable(file_stream_lifetime_testing src/component/file_stream_lifetime_testing.c
  src/unit/analysis_test_support.c $<TARGET_OBJECTS:file_stream_lifetime_fixture>)
target_link_libraries(file_stream_lifetime_testing PRIVATE goat_validation m)
add_dependencies(unit_testing file_stream_lifetime_testing)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/file-stream-lifetime")
add_test(NAME integration.file_stream_lifetime COMMAND "${CMAKE_COMMAND}"
  -DPROGRAM=$<TARGET_FILE:file_stream_lifetime_testing>
  -DMODE=${CMAKE_CURRENT_SOURCE_DIR}/data/streams/file_lifetime.goat
  -P "${CMAKE_CURRENT_SOURCE_DIR}/support/resource_cleanup_check.cmake")
set_tests_properties(integration.file_stream_lifetime PROPERTIES
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/file-stream-lifetime"
  LABELS "integration;file-system;resource-boundary" TIMEOUT 30)

add_executable(process_isolation_testing src/component/process_isolation_testing.c)
target_link_libraries(process_isolation_testing PRIVATE goat_validation m)
add_test(NAME core.process_isolation COMMAND process_isolation_testing)
set_tests_properties(core.process_isolation PROPERTIES LABELS "integration" TIMEOUT 20)

# Build with the other process component runner in both Debug entrypoints.
add_executable(process_completion_testing src/component/process_completion_testing.c)
target_link_libraries(process_completion_testing PRIVATE goat_common)
add_dependencies(process_isolation_testing process_completion_testing)
add_test(NAME core.process_completion COMMAND process_completion_testing)
set_tests_properties(core.process_completion PROPERTIES LABELS "integration" TIMEOUT 20)

# Both Debug entrypoints already build the process isolation runner.
add_executable(process_registry_testing src/component/process_registry_testing.c)
target_link_libraries(process_registry_testing PRIVATE goat_validation m)
add_dependencies(process_isolation_testing process_registry_testing)
add_test(NAME core.process_registry COMMAND process_registry_testing)
set_tests_properties(core.process_registry PROPERTIES LABELS "integration" TIMEOUT 20)

add_executable(process_stop_testing src/component/process_stop_testing.c)
target_link_libraries(process_stop_testing PRIVATE goat_validation m)
add_dependencies(process_isolation_testing process_stop_testing)
add_test(NAME core.process_stop COMMAND process_stop_testing)
set_tests_properties(core.process_stop PROPERTIES LABELS "integration" TIMEOUT 20)

add_test(NAME core.process_stop_initialization COMMAND gc_module_initialization_testing stop-workers)
set_tests_properties(core.process_stop_initialization PROPERTIES LABELS "integration;gc-acceptance;gc-regression" TIMEOUT 20)

add_executable(process_wait_testing src/component/process_wait_testing.c)
target_link_libraries(process_wait_testing PRIVATE goat_validation m)
add_dependencies(process_isolation_testing process_wait_testing)
add_test(NAME core.process_wait COMMAND process_wait_testing)
set_tests_properties(core.process_wait PROPERTIES LABELS "integration" TIMEOUT 20)

add_executable(io_queue_testing src/component/io_queue_testing.c)
target_link_libraries(io_queue_testing PRIVATE goat_common)
add_dependencies(process_isolation_testing io_queue_testing)
add_test(NAME core.io_queue COMMAND io_queue_testing)
set_tests_properties(core.io_queue PROPERTIES LABELS "integration" TIMEOUT 20)

add_executable(process_io_wait_testing src/component/process_io_wait_testing.c
    $<TARGET_OBJECTS:standard_input_fixture>)
target_link_libraries(process_io_wait_testing PRIVATE goat_validation m)
add_dependencies(process_isolation_testing process_io_wait_testing)
add_test(NAME core.process_io_wait COMMAND process_io_wait_testing)
set_tests_properties(core.process_io_wait PROPERTIES LABELS "integration" TIMEOUT 20)

add_executable(io_driver_testing src/component/io_driver_testing.c)
target_link_libraries(io_driver_testing PRIVATE goat_common)
add_dependencies(process_isolation_testing io_driver_testing)
add_test(NAME core.io_driver COMMAND io_driver_testing)
set_tests_properties(core.io_driver PROPERTIES LABELS "integration" TIMEOUT 25)

add_executable(exit_flush_testing src/component/exit_flush_testing.c)
target_link_libraries(exit_flush_testing PRIVATE goat_common)
add_dependencies(process_isolation_testing exit_flush_testing)
add_test(NAME core.exit_flush COMMAND exit_flush_testing)
set_tests_properties(core.exit_flush PROPERTIES LABELS "integration;process-exit-migration" TIMEOUT 20)

add_executable(host_memory_diagnostics_testing src/component/host_memory_diagnostics_testing.c)
target_link_libraries(host_memory_diagnostics_testing PRIVATE core goat_validation m)
add_dependencies(exit_flush_testing host_memory_diagnostics_testing)
add_test(NAME core.host_memory_diagnostics
  COMMAND ${CMAKE_COMMAND} -DFIXTURE=$<TARGET_FILE:host_memory_diagnostics_testing>
    -DMEMORY_DEBUG=$<NOT:$<CONFIG:Release>> -P ${PROJECT_SOURCE_DIR}/test/check_host_memory_diagnostics.cmake)
set_tests_properties(core.host_memory_diagnostics PROPERTIES LABELS "integration;process-exit-migration" TIMEOUT 40)

add_executable(process_exit_output_testing src/component/process_exit_output_testing.c)
target_link_libraries(process_exit_output_testing PRIVATE goat_validation m)
add_dependencies(exit_flush_testing process_exit_output_testing)
add_test(NAME core.process_exit_output COMMAND process_exit_output_testing)
set_tests_properties(core.process_exit_output PROPERTIES LABELS "integration;process-exit-migration" TIMEOUT 30)
