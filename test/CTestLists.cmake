# Copyright 2026 Ivan Kniazkov
# Distributed under the MIT license; see LICENSE.txt.
find_program(GOAT_TEST_BASH bash)
function(goat_suite name labels)
  add_test(NAME ${name} COMMAND ${ARGN})
  set_tests_properties(${name} PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    LABELS "${labels}" TIMEOUT 600 RUN_SERIAL TRUE
    ENVIRONMENT "CC=${CMAKE_C_COMPILER}")
endfunction()
include("${CMAKE_CURRENT_SOURCE_DIR}/ScenarioRegistration.cmake")
function(goat_shell name labels script)
  if(GOAT_TEST_BASH)
    goat_suite(${name} "${labels}" "${GOAT_TEST_BASH}" "${PROJECT_SOURCE_DIR}/scripts/${script}" ${ARGN})
  else()
    goat_suite(${name} "${labels};unavailable" "${CMAKE_COMMAND}" -E echo "Unavailable: Bash is required")
    set_tests_properties(${name} PROPERTIES DISABLED TRUE)
  endif()
endfunction()
foreach(scenario alive-wait kill deadline close owner-death condition)
  goat_scenario(process.watch.${scenario} "process-watch" TIMEOUT 20 COMMAND
    "$<TARGET_FILE:process_watch_testing>" "${scenario}")
endforeach()
foreach(scenario
  success
  mismatch
  binary-mismatch
  crlf
  strict-crlf
  exit
  crash
  timeout
  cumulative
  invalid-timeout
  host-hang
  host-crash
  command
  start-error
  cleanup-failure
  barrier
  barrier-wrong
  barrier-eof
  barrier-timeout
  barrier-after-timeout
  barrier-action-failure
  barrier-action-deadline
  barrier-nested
  barrier-null
  barrier-empty
  scoped-shorter
  scoped-no-extension
  scoped-restore
  scoped-nested
  scoped-zero
  scoped-null
  scoped-expired
  handshake
  handshake-wrong
  handshake-early
  handshake-timeout
  handshake-hold-timeout
  handshake-after-timeout
)
  goat_scenario(framework.execution.${scenario} "scenario-execution" TIMEOUT 30 COMMAND "$<TARGET_FILE:scenario_execution_testing>"
    "${scenario}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
  # Internal deadlines are at most 5 seconds; leave time for process-tree cleanup and artifacts.
  set_tests_properties(framework.execution.${scenario} PROPERTIES TIMEOUT 30)
endforeach()
set(context_scenarios success failure keep-work isolation invalid cleanup-error parallel)
if(WIN32)
  list(APPEND context_scenarios sharing-released sharing-held)
endif()
foreach(scenario IN LISTS context_scenarios)
  goat_scenario(framework.context.${scenario} "scenario-context" TIMEOUT 30 COMMAND "$<TARGET_FILE:scenario_context_testing>"
    "${scenario}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
  set_tests_properties(framework.context.${scenario} PROPERTIES TIMEOUT 30)
endforeach()
foreach(scenario
  roundtrip
  large
  poll
  capture
  legacy
  file
  dialog
  dialog-poll
  timeout
  stop
  output-error
  input-error
  invalid-size
  invalid-options
)
  goat_scenario(process.stream.${scenario} "process-stream" TIMEOUT 20 COMMAND "$<TARGET_FILE:child_process_stream_testing>" "${scenario}")
  set_tests_properties(process.stream.${scenario} PROPERTIES TIMEOUT 20)
endforeach()
foreach(scenario
  env
  inherit
  empty-env
  empty
  binary
  early-close
  timeout
  start-error
  invalid
  poll
  stop
)
  goat_scenario(process.input.${scenario} "process-input" TIMEOUT 20 COMMAND "$<TARGET_FILE:child_process_input_testing>" "${scenario}")
  set_tests_properties(process.input.${scenario} PROPERTIES TIMEOUT 20)
endforeach()
foreach(scenario validation selection unknown list skip continuation keep-work explicit-skip)
  goat_scenario(framework.registry.${scenario} "scenario-registry" TIMEOUT 30 COMMAND
    "$<TARGET_FILE:scenario_registry_testing>" "${scenario}"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
file(RELATIVE_PATH registry_relative_data "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
goat_scenario(framework.registry.relative-paths "scenario-registry" TIMEOUT 30 COMMAND
  "$<TARGET_FILE:scenario_registry_testing>" selection . "${registry_relative_data}")
set_tests_properties(framework.registry.relative-paths PROPERTIES WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
goat_scenario(framework.registry.scheduling "scenario-registry" TIMEOUT 180 COMMAND
  "${CMAKE_COMMAND}" "-DCTEST=${CMAKE_CTEST_COMMAND}" "-DGENERATOR=${CMAKE_GENERATOR}"
  "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
  "-DRUNNER=$<TARGET_FILE:scenario_registry_testing>" "-DBUILD=${CMAKE_BINARY_DIR}"
  "-DDATA=${PROJECT_SOURCE_DIR}/test/data"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/check_scenario_scheduling.cmake")
goat_suite(core.unit "core" $<TARGET_FILE:unit_testing>)
goat_suite(core.json "core;json" $<TARGET_FILE:module_json_testing>)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING AND goat_loader_bash)
  goat_suite(core.extension_namespace "core;extension-namespace" "${CMAKE_COMMAND}" -E env
    "CC=${CMAKE_C_COMPILER}" "${goat_loader_bash}"
    "${PROJECT_SOURCE_DIR}/examples/native/console/research/linux-loader/namespace.sh"
    $<TARGET_FILE:module_linux_namespace_testing> "${CMAKE_BINARY_DIR}")
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  goat_suite(core.extension_namespace "core;extension-namespace" $<TARGET_FILE:module_linux_namespace_testing>
    "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.gbin")
endif()
if(TEST core.extension_namespace)
  set_tests_properties(core.extension_namespace PROPERTIES TIMEOUT 120)
endif()
if(WIN32)
  goat_suite(core.extension_sxs "core;extension-sxs" $<TARGET_FILE:module_windows_sxs_testing>
    "$<TARGET_FILE_DIR:sxs_sdk_journal_1>" "$<TARGET_FILE_DIR:sxs_sdk_journal_2>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.bytecode.bin")
else()
  goat_suite(core.extension_sxs "core;extension-sxs" $<TARGET_FILE:module_windows_sxs_testing>
    "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.gbin")
endif()
set_tests_properties(core.extension_sxs PROPERTIES TIMEOUT 120)
goat_suite(core.extension_pe_graph "core;extension-pe" $<TARGET_FILE:module_windows_pe_testing>
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.bytecode.bin")
if(WIN32)
  goat_suite(core.extension_pe_real "core;extension-pe" $<TARGET_FILE:module_windows_pe_testing>
    "$<TARGET_FILE_DIR:pe_qualification_journal_1>" "$<TARGET_FILE_DIR:pe_qualification_journal_2>"
    auto auto "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.bytecode.bin")
endif()
goat_suite(core.extension_elf_graph "core;extension-elf" $<TARGET_FILE:module_linux_elf_testing>
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.bytecode.bin")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING AND goat_loader_bash)
  goat_suite(core.extension_elf_real "core;extension-elf" "${CMAKE_COMMAND}" -E env
    "CC=${CMAKE_C_COMPILER}" "${goat_loader_bash}"
    "${PROJECT_SOURCE_DIR}/examples/native/console/research/linux-loader/qualification.sh"
    $<TARGET_FILE:module_linux_elf_testing> "${CMAKE_BINARY_DIR}")
endif()
goat_scenario(core.extension_host "core;extension-host" TIMEOUT 60 COMMAND
  $<TARGET_FILE:module_extension_host_testing>)
goat_scenario(core.extension_host_admission "core;extension-host" TIMEOUT 60 COMMAND
  $<TARGET_FILE:module_extension_host_testing> admission)
goat_scenario(core.extension_call "core;extension-call" TIMEOUT 30 COMMAND
  $<TARGET_FILE:module_extension_call_testing>)
goat_suite(core.extension_selection "core;extension-selection" $<TARGET_FILE:module_extension_testing>
  "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.bytecode.bin"
  "$<TARGET_FILE:extension_journal_fixture>" "${CMAKE_BINARY_DIR}")
goat_suite(core.extension_bundle "core;extension-bundle" $<TARGET_FILE:module_extension_bundle_testing>
  "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.bytecode.bin"
  "$<TARGET_FILE:extension_journal_fixture>" "${CMAKE_BINARY_DIR}")
goat_suite(core.extension_image_lifetime "core;extension-image-lifetime" $<TARGET_FILE:module_extension_bundle_testing>
  "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors/empty.bytecode.bin"
  "$<TARGET_FILE:extension_journal_fixture>" "${CMAKE_BINARY_DIR}" image-lifetime)
goat_suite(core.analysis "core;analysis" $<TARGET_FILE:analysis_testing> "${PROJECT_SOURCE_DIR}/test/data/analysis")
goat_suite(core.functional "core;functional" "${CMAKE_COMMAND}"
  "-DGOAT=$<TARGET_FILE:goat>" "-DRUNNER=$<TARGET_FILE:functional_testing>"
  "-DSOURCE=${PROJECT_SOURCE_DIR}/test/data/functional" "-DWORK=${CMAKE_BINARY_DIR}/ctest-functional"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/run_functional.cmake")
# These fixtures and controls need neither Python, Bash nor Graphviz.
goat_scenario(integration.graph "integration;graph-validation-migration" TIMEOUT 210 COMMAND
  "$<TARGET_FILE:graph_scenarios>" integration.graph "${CMAKE_BINARY_DIR}"
  "${PROJECT_SOURCE_DIR}/test/data/graph" "${PROJECT_SOURCE_DIR}/test/data/graph")
goat_scenario(integration.graph_controls "integration;graph-validation-migration" TIMEOUT 180 COMMAND
  "$<TARGET_FILE:graph_scenarios>" integration.graph_controls
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data/graph"
  "${PROJECT_SOURCE_DIR}/test/data/graph")
# Preserve the 900-second scenario budget plus supervisor/cleanup margin.
goat_scenario(integration.module_book "integration;module-book-migration" TIMEOUT 960 COMMAND
  "$<TARGET_FILE:module_book_scenarios>" integration.module_book
  "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat-inspect>" "$<TARGET_FILE:goat-merge>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}")
goat_scenario(integration.module_book.controls "integration;module-book-migration" TIMEOUT 180 COMMAND
  "$<TARGET_FILE:module_book_scenarios>" integration.module_book.controls
  "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat-inspect>" "$<TARGET_FILE:goat-merge>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}")
set(child_process_cases
  empty
  exit
  stdin
  closed-input
  inherit
  parent
  stdin-open-pipe
  stdin-file
  stdin-pty
  capture-exact
  capture-over
  capture-large
  arguments
  missing
  expired
  stop
  timeout-pause
  timeout-continuous
  timeout-budget
  timeout-tree
  crash
  tree-exit
  tree-fail
  tree-crash
  owner-isolation
  owner-group-term
  parent-death
  launch-death-00
  launch-death-01
  launch-death-02
  launch-death-03
  launch-death-04
  launch-death-05
  launch-death-06
  launch-death-07
  launch-death-08
  launch-death-09
  launch-death-10
  launch-death-11
  launch-death-12
  launch-death-13
  launch-death-14
  launch-death-15
  launch-death-16
  launch-death-17
  launch-death-18
  launch-death-19
  compiler-probe
  invalid-timeout-zero
  invalid-timeout-negative
  invalid-timeout-decimal
  invalid-timeout-empty
  invalid-timeout-plus
  invalid-timeout-overflow
  invalid-timeout-huge
)
foreach(child_process_case IN LISTS child_process_cases)
  goat_scenario(integration.child_process.${child_process_case} "integration;child-process-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:child_process_scenarios>" "integration.child_process.${child_process_case}"
    "$<TARGET_FILE:child_process_testing>" "$<TARGET_FILE:goat>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(fallback_case
    empty
    tree-exit
    tree-fail
    tree-crash
    timeout-tree
    owner-isolation
    owner-group-term
    parent-death
    launch-death-00
    launch-death-01
    launch-death-02
    launch-death-03
    launch-death-04
    launch-death-05
    launch-death-06
    launch-death-07
    launch-death-08
    launch-death-09
    launch-death-10
    launch-death-11
    launch-death-12
    launch-death-13
    launch-death-14
    launch-death-15
    launch-death-16
    launch-death-17
    launch-death-18
    launch-death-19
  )
    goat_scenario(integration.child_process_proc_fallback.${fallback_case}
      "integration;child-process-migration;proc-fallback" TIMEOUT 150 COMMAND
      "$<TARGET_FILE:child_process_scenarios>" "integration.child_process.${fallback_case}"
      "$<TARGET_FILE:child_process_proc_fallback_testing>" "$<TARGET_FILE:goat>"
      "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
  endforeach()
  set_tests_properties(integration.child_process_proc_fallback.owner-isolation PROPERTIES TIMEOUT 300)
endif()
# Keep the independent 120-second scenario deadline; allow two owned cleanup margins.
set_tests_properties(integration.child_process.owner-isolation PROPERTIES TIMEOUT 300)
goat_scenario(integration.zip "integration;zip-migration" TIMEOUT 200 COMMAND
  "$<TARGET_FILE:zip_scenarios>" integration.zip "$<TARGET_FILE:zip_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
goat_scenario(integration.module_container "integration;container-migration" TIMEOUT 200 COMMAND
  "$<TARGET_FILE:module_container_scenarios>" integration.module_container "$<TARGET_FILE:module_container_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
goat_scenario(integration.module_bytecode "integration;module-bytecode-migration" TIMEOUT 200 COMMAND
  "$<TARGET_FILE:module_bytecode_scenarios>" integration.module_bytecode "$<TARGET_FILE:module_bytecode_testing>"
  "${CMAKE_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
goat_scenario(integration.module_native "integration;module-abi-native-migration" TIMEOUT 240 COMMAND
  "$<TARGET_FILE:module_native_scenarios>" integration.module_native "$<TARGET_FILE:module_native_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
goat_scenario(integration.module_abi "integration;module-abi-native-migration" TIMEOUT 240 COMMAND
  "$<TARGET_FILE:module_abi_scenarios>" integration.module_abi "$<TARGET_FILE:module_abi_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
set(native_artifact_path "${PROJECT_SOURCE_DIR}/test/data/native-artifact/scenarios.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_artifact_path}")
file(STRINGS "${native_artifact_path}" native_artifact_lines REGEX "^[ ]+\"id\":")
foreach(native_artifact_line IN LISTS native_artifact_lines)
  string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" native_artifact_id "${native_artifact_line}")
  goat_scenario(${native_artifact_id} "integration;native-artifact-migration" TIMEOUT 90 COMMAND
    "$<TARGET_FILE:native_artifact_scenarios>" "${native_artifact_id}"
    "$<TARGET_FILE:native_artifact_testing>" "${CMAKE_C_COMPILER}" "${PROJECT_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/native-artifact")
endforeach()
set(native_requirements_path "${PROJECT_SOURCE_DIR}/test/data/native-requirements/scenarios.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_requirements_path}")
file(STRINGS "${native_requirements_path}" native_requirements_lines REGEX "^[ ]+\"id\":")
set(native_requirements_ids)
foreach(native_requirements_line IN LISTS native_requirements_lines)
  string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" native_requirements_id "${native_requirements_line}")
  list(APPEND native_requirements_ids "${native_requirements_id}")
endforeach()
foreach(native_requirements_case IN ITEMS
  stack-main
  stack-worker
  stack-small
  stack-limited
  stack-blocked
)
  list(APPEND native_requirements_ids "integration.native_requirements.${native_requirements_case}")
endforeach()
foreach(native_requirements_id IN LISTS native_requirements_ids)
  goat_scenario(${native_requirements_id} "integration;native-requirements-migration" TIMEOUT 30 COMMAND
    "$<TARGET_FILE:native_requirements_scenarios>" "${native_requirements_id}"
    "$<TARGET_FILE:native_requirements_testing>" "${PROJECT_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/native-requirements")
endforeach()
# Supplemental regressions are separate from the frozen migration corpus.
foreach(native_requirements_case IN ITEMS
  pe-msvcrt-hypot
  pe-msvcrt-hypot-unknown
  pe-kernel-IsDBCSLeadByteEx-msvcrt
  pe-kernel-IsDBCSLeadByteEx-ucrt
)
  goat_scenario(integration.native_requirements.${native_requirements_case} "integration;native-requirements-migration" TIMEOUT 30 COMMAND
    "$<TARGET_FILE:native_requirements_scenarios>" "integration.native_requirements.${native_requirements_case}"
    "$<TARGET_FILE:native_requirements_testing>" "${PROJECT_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/native-requirements-regressions")
endforeach()
foreach(native_toolchains_case IN ITEMS
  dependency-failure
  dependency-empty
  dependency-missing
  dependency-invalid
  dependency-timeout
  cache
  reprobe
  linux-relro
  unicode-temp
  timeout-cache
  unsupported-target
  zero-timeout
  absent-compiler
  link-failure
  hang-query
  hang-link
  avx2
  sha2
  crypto
  foreign-libc
  musl-trace
  musl-crypto
  unknown-profile
  path-first
  path-fallback
  path-timeout
  path-unsearched
  path-list
  explicit-failure
)
  goat_scenario(integration.native_toolchains.${native_toolchains_case} "integration;native-toolchains-migration" TIMEOUT 510 COMMAND
    "$<TARGET_FILE:native_toolchains_scenarios>" "integration.native_toolchains.${native_toolchains_case}"
    "$<TARGET_FILE:native_toolchain_testing>" "${CMAKE_C_COMPILER}" host
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(native_cleanup_case IN ITEMS
  empty-inventory
  failure-exit-auto
  failure-exit-required
  failure-silent-auto
  failure-silent-required
  cleaner-death-auto-normal
  cleaner-death-auto-exit
  cleaner-death-required-normal
  cleaner-death-required-exit
  normal-normal
  normal-exit
  module-descriptor-auto-normal
  module-descriptor-auto-exit
  module-descriptor-required-normal
  module-descriptor-required-exit
  module-archive-auto-normal
  module-archive-auto-exit
  module-archive-required-normal
  module-archive-required-exit
  saved-library
  compiled-artifacts
  interrupted-build
)
  goat_scenario(integration.native_cleanup.${native_cleanup_case} "integration;native-cleanup-migration" TIMEOUT 510 COMMAND
    "$<TARGET_FILE:native_cleanup_scenarios>" "integration.native_cleanup.${native_cleanup_case}"
    "$<TARGET_FILE:native_cleanup_testing>" "${CMAKE_C_COMPILER}" "${PROJECT_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/native-cleanup")
endforeach()
foreach(module_build_case
  numeric
  empty-required
  empty-off
  empty-auto-explicit
  included
  missing-auto
  missing-required
  unsupported-target
  foreign-target
  only-dependency
  import-requirements
  literal-forwarder
  alias-forwarder
  file-alias-forwarder
  receiver-proof
  facade-forwarder
  ordinary-import-body
  lazy-import-guards
  missing-helper-service
)
  goat_scenario(integration.module_build.${module_build_case} "integration;module-build-library-migration" TIMEOUT 390 COMMAND
    "$<TARGET_FILE:module_build_scenarios>" "integration.module_build.${module_build_case}"
    "$<TARGET_FILE:module_import_execution_testing>" "${CMAKE_C_COMPILER}"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(module_library_case
  original
  valid
  missing-descriptor
  writable-descriptor
  bad-magic
  overflow
  outside-image
  unterminated
  different-name
  missing-last-symbol
  data-symbol
  data-in-text
  valid-sysv
  data-in-text-sysv
  object-alias-sysv
  function-alias-sysv
  valid-gnu
  data-in-text-gnu
  object-alias-gnu
  function-alias-gnu
  valid-both
  data-in-text-both
  object-alias-both
  function-alias-both
  unreadable-descriptor
  foreign-owner
)
  goat_scenario(integration.module_library.${module_library_case} "integration;module-build-library-migration" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:module_library_scenarios>" "integration.module_library.${module_library_case}"
    "$<TARGET_FILE:module_import_execution_testing>" "$<TARGET_FILE:module_library_testing>" "${CMAKE_C_COMPILER}"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(module_loading_case
  off
  valid-auto
  valid-required
  no-match-auto
  no-match-required
  plain-auto
  plain-required
  foreign-auto
  foreign-required
  abi1-auto
  abi1-required
  ambiguous-auto
  ambiguous-required
  ambiguous-off
  damaged-off
  damaged-auto
  damaged-required
  os-auto
  os-required
  descriptor-missing-auto
  descriptor-missing-required
  descriptor-mismatch-auto
  descriptor-mismatch-required
  descriptor-overflow-auto
  descriptor-overflow-required
  descriptor-short-auto
  descriptor-short-required
  descriptor-writable-auto
  descriptor-writable-required
  symbol-missing-auto
  symbol-missing-required
  bad-status-auto
  bad-status-required
  bad-result-auto
  bad-result-required
  write-before-auto
  write-before-required
  write-partial-auto
  write-partial-required
  cleaner-exit-auto
  cleaner-exit-required
  cleaner-silent-auto
  cleaner-silent-required
  real-producer-auto
  real-producer-required
  unicode
  allocated-string-auto
  allocated-string-required
  static-string-auto
  static-string-required
  dormant
  concurrent-auto
  concurrent-required
  dependency-valid-auto
  dependency-valid-required
  import-only
  dependency-only
  dependency-bytecode
  dependency-foreign
  dep-failure-os-auto
  dep-failure-os-required
  dep-failure-symbol-missing-auto
  dep-failure-symbol-missing-required
  dep-failure-descriptor-mismatch-auto
  dep-failure-descriptor-mismatch-required
  foreign-corrupt-dependency-off
  foreign-corrupt-dependency-auto
  foreign-corrupt-dependency-required
  isolated-write-before
  isolated-write-partial
  global-exit
  global-silent
  integrity-auto
  integrity-required
  all-symbols
  pending-exit-write-auto
  pending-exit-write-required
  pending-exit-write-fail-auto
  pending-exit-write-fail-required
  concurrent-write-fail
  concurrent-cleaner-fail
  caught-auto
  caught-required
  linked-imports
  frozen
  stop-poll-generated
  late-stop-return
  late-control-stop-return
  native-quarantine-boundary
  continued-auto
  continued-auto-exit
  continued-required
  continued-required-exit
  late-worker
  nonreturning-loop-auto
  nonreturning-loop-required
  nonreturning-block-auto
  nonreturning-block-required
  killed-owner
  held-auto
  held-required
)
  goat_scenario(integration.module_loading.${module_loading_case} "integration;module-loading-migration" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:module_loading_scenarios>" "integration.module_loading.${module_loading_case}"
    "$<TARGET_FILE:module_loading_testing>" "$<TARGET_FILE:module_import_execution_testing>" "${CMAKE_C_COMPILER}"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/test/data/module-inspect/cases.json")
file(STRINGS "${PROJECT_SOURCE_DIR}/test/data/module-inspect/cases.json" module_inspect_ids REGEX "^[ ]+\"id\":")
foreach(module_inspect_line IN LISTS module_inspect_ids)
  string(REGEX REPLACE "^[ ]+\"id\": \"([^\"]+)\",?$" "\\1" module_inspect_id "${module_inspect_line}")
  goat_scenario(integration.module_inspect.${module_inspect_id} "integration;module-inspect-migration" TIMEOUT 210 COMMAND
    "$<TARGET_FILE:module_inspect_scenarios>" "integration.module_inspect.${module_inspect_id}"
    "$<TARGET_FILE:goat-inspect>" "${CMAKE_C_COMPILER}" "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1")
endforeach()
set(inspect_probe_cases
  success
  capture-0
  capture-65536
  capture-65537
  capture-262144
  stdin
  load-crash
  load-hang
  output-hang
  unload-crash
  unload-hang
  load-exit-zero
  default-timeout
  descriptor-missing
  descriptor-mismatch
  descriptor-overflow
  symbol-missing
  load-error
  explicit-current
  foreign
  opposite-os-compatible
  diamond
  diamond-foreign
  first-candidate-current
  first-candidate-foreign
  later-candidate-foreign
  missing-transitive
  repacked-still-missing
  repacked-complete
  invalid-graph
  text-output
  fault-start
  fault-capture
  fault-unload
  fault-diagnostic
  fault-exit-nonzero
  fault-exit-hang
  cleaner-start-exit
  cleaner-start-silent
  cleanup-timeout-valid
  cleanup-timeout-load-exit-zero
  cleanup-timeout-load-crash
  cleanup-timeout-load-hang
  owner-killed-before-extraction
  tree
  tree-crash
  tree-hang
  owner-killed
)
foreach(inspect_probe_case IN LISTS inspect_probe_cases)
  goat_scenario(integration.inspect_probe.${inspect_probe_case} "integration;inspect-probe-migration" TIMEOUT 210 COMMAND
    "$<TARGET_FILE:inspect_probe_scenarios>" "integration.inspect_probe.${inspect_probe_case}"
    "$<TARGET_FILE:goat-inspect>" "$<TARGET_FILE:module_import_execution_testing>" "${CMAKE_C_COMPILER}"
    "$<TARGET_FILE:inspect_probe_testing>" "$<TARGET_FILE:goat-merge>" "${PROJECT_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/docs/module-format-v1")
endforeach()
set(module_cli_cases
  missing-include
  basic
  override-valid
  native-overrides
  damaged-native
  search-precedence
  cycle
  descriptor-link
  direct-source
  descriptor-context
  listing
  listing-link-fail
  listing-missing
  listing-path
  listing-timeout
  auto-preferred
  auto-fallback
  listing-mixed
  explicit-no-fallback
  off-no-probe
  controlled-native
  descriptor-off
  default-auto
  dependency-native-required
  reports
  resources
  resource-api
  extensions
  uppercase
  source-collision
  hardlink-output
  directory-output
  symlink-output
  legacy
)
foreach(index RANGE 0 10)
  list(APPEND module_cli_cases invalid-descriptor-${index})
endforeach()
foreach(index RANGE 0 3)
  list(APPEND module_cli_cases invalid-timeout-${index})
endforeach()
foreach(index RANGE 0 2)
  list(APPEND module_cli_cases raw-valid-${index})
endforeach()
foreach(index RANGE 0 17)
  list(APPEND module_cli_cases raw-invalid-${index})
endforeach()
foreach(module_cli_case IN LISTS module_cli_cases)
  goat_scenario(integration.module_cli.${module_cli_case} "integration;module-cli-migration" TIMEOUT 210 COMMAND
    "$<TARGET_FILE:module_cli_scenarios>" "integration.module_cli.${module_cli_case}"
    "$<TARGET_FILE:goat>" "$<TARGET_FILE:native_toolchain_testing>" "${CMAKE_C_COMPILER}"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(module_delivery_case IN ITEMS
  producer
  execution
  unknown-abi
  windows-runtimes
  dependencies
  integrity-native-hash
  integrity-bytecode-hash
  integrity-json
  compression-stored
  compression-mixed
  controls
  end-to-end
)
  goat_scenario(integration.module_delivery.${module_delivery_case} "integration;module-delivery-migration" TIMEOUT 600 COMMAND
    "$<TARGET_FILE:module_delivery_scenarios>" "integration.module_delivery.${module_delivery_case}"
    "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat-inspect>" "$<TARGET_FILE:goat-merge>" "${CMAKE_C_COMPILER}"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1")
endforeach()
foreach(requirements_case IN ITEMS audit controls)
  goat_scenario(integration.module_delivery_requirements.${requirements_case} "integration;module-delivery-requirements-migration" TIMEOUT 1020 COMMAND
    "$<TARGET_FILE:module_delivery_requirements_scenarios>" "integration.module_delivery_requirements.${requirements_case}"
    "$<TARGET_FILE:goat>" "$<TARGET_FILE:native_toolchain_testing>" "$<TARGET_FILE:module_native_testing>" "${CMAKE_C_COMPILER}"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1")
endforeach()

foreach(native_exit_case IN ITEMS
  exit-prefixes
  code-0
  code-7
  code-255
  invalid-0
  invalid-1
  invalid-2
  invalid-3
  invalid-4
  invalid-5
  arity-0
  arity-2
  invalid-then-valid
  native-initializer
  native-no-finally
  exit-forged
  exit-ignored
  legacy-call-0
  legacy-call-7
  legacy-call-255
  legacy-invalid
  legacy-initializer
  legacy-forged-257
  legacy-forged-258
  division-zero-module
  division-zero-legacy
  loop-vm
  loop-native
  block-vm
  block-native
  research-loop-vm-last
  research-loop-vm-sibling
  research-loop-native-last
  research-loop-native-sibling
  research-block-vm-last
  research-block-vm-sibling
  research-block-native-last
  research-block-native-sibling
)
  goat_scenario(integration.native_exit.${native_exit_case} "integration;native-exit-values-migration" TIMEOUT 110 COMMAND
    "$<TARGET_FILE:native_exit_scenarios>" "integration.native_exit.${native_exit_case}"
    "$<TARGET_FILE:module_dispatch_testing>" "${CMAKE_C_COMPILER}" "${PROJECT_SOURCE_DIR}"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/native-exit")
endforeach()
foreach(native_values_case IN ITEMS abi-values unsafe-character-vm required-unsafe-only)
  goat_scenario(integration.module_native_values.${native_values_case} "integration;native-exit-values-migration" TIMEOUT 310 COMMAND
    "$<TARGET_FILE:module_native_values_scenarios>" "integration.module_native_values.${native_values_case}"
    "$<TARGET_FILE:module_import_execution_testing>" "$<TARGET_FILE:module_native_values_testing>"
    "${CMAKE_C_COMPILER}" "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data"
    "${PROJECT_SOURCE_DIR}/test/data/module-native-values")
endforeach()
set(dispatch_consistency_ids
  integration.module_dispatch.identity
  integration.module_consistency.api
  integration.module_consistency.producer-identities
  integration.module_consistency.null-result
  integration.module_consistency.nested-range
)
foreach(dispatch_consistency_fixture dispatch consistency)
  set(dispatch_consistency_path "${PROJECT_SOURCE_DIR}/test/data/module-dispatch-consistency/${dispatch_consistency_fixture}.json")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dispatch_consistency_path}")
  file(STRINGS "${dispatch_consistency_path}" dispatch_consistency_lines REGEX "^    \"id\":")
  foreach(dispatch_consistency_line IN LISTS dispatch_consistency_lines)
    string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" dispatch_consistency_id "${dispatch_consistency_line}")
    list(APPEND dispatch_consistency_ids "${dispatch_consistency_id}")
  endforeach()
endforeach()
foreach(dispatch_consistency_id IN LISTS dispatch_consistency_ids)
  set(dispatch_consistency_timeout 240)
  if(dispatch_consistency_id STREQUAL "integration.module_consistency.producer-identities")
    set(dispatch_consistency_timeout 330)
  endif()
  goat_scenario(${dispatch_consistency_id} "integration;module-dispatch-consistency-migration" TIMEOUT ${dispatch_consistency_timeout} COMMAND
    "$<TARGET_FILE:module_dispatch_consistency_scenarios>" "${dispatch_consistency_id}"
    "$<TARGET_FILE:module_dispatch_testing>" "$<TARGET_FILE:module_consistency_testing>" "$<TARGET_FILE:goat>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
set(validation_ids)
foreach(validation_fixed
  api
  file-default
  file-exact-limit
  file-archive-limit
  file-missing
  constructor.compiler
  constructor.loader
  constructor.inspect
  constructor.merge
)
  list(APPEND validation_ids "integration.module_validation.${validation_fixed}")
endforeach()
set(validation_path "${PROJECT_SOURCE_DIR}/test/data/module-validation/scenarios.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${validation_path}")
file(STRINGS "${validation_path}" validation_lines REGEX "^    \"id\":")
foreach(validation_line IN LISTS validation_lines)
  string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" validation_id "${validation_line}")
  list(APPEND validation_ids "${validation_id}")
endforeach()
foreach(validation_id IN LISTS validation_ids)
  goat_scenario(${validation_id} "integration;module-validation-migration" TIMEOUT 210 COMMAND
    "$<TARGET_FILE:module_validation_scenarios>" "${validation_id}" "$<TARGET_FILE:module_validation_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endforeach()
set(writer_ids integration.module_writer.api)
foreach(writer_fixed
  new
  replace
  hardlink
  same-output
  missing-parent
  directory
  symlink
  fifo
  fault-write
  fault-close
  fault-validation
  fault-prepare
  fault-rename
)
  list(APPEND writer_ids "integration.module_writer.publication.${writer_fixed}")
endforeach()
set(writer_path "${PROJECT_SOURCE_DIR}/test/data/module-writer/scenarios.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${writer_path}")
file(STRINGS "${writer_path}" writer_lines REGEX "^    \"id\":")
foreach(writer_line IN LISTS writer_lines)
  string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" writer_id "${writer_line}")
  list(APPEND writer_ids "${writer_id}")
  if(writer_id MATCHES "\\.invalid-|\\.limit-one$")
    string(REPLACE "integration.module_writer." "integration.module_writer.publication." writer_publication "${writer_id}")
    list(APPEND writer_ids "${writer_publication}")
  endif()
endforeach()
foreach(writer_id IN LISTS writer_ids)
  goat_scenario(${writer_id} "integration;module-writer-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:module_writer_scenarios>" "${writer_id}" "$<TARGET_FILE:module_writer_testing>" "$<TARGET_FILE:module_writer_fault_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
goat_scenario(integration.module_sources "integration;module-sources-files-migration" TIMEOUT 240 COMMAND
  "$<TARGET_FILE:module_sources_scenarios>" integration.module_sources "$<TARGET_FILE:module_sources_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
goat_scenario(integration.module_search "integration;module-search-migration" TIMEOUT 240 COMMAND
  "$<TARGET_FILE:module_search_scenarios>" integration.module_search "$<TARGET_FILE:module_search_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
goat_scenario(integration.module_dependencies "integration;module-dependencies-migration" TIMEOUT 240 COMMAND
  "$<TARGET_FILE:module_dependencies_scenarios>" integration.module_dependencies "$<TARGET_FILE:module_dependencies_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
goat_scenario(integration.module_graph "integration;module-graph-migration" TIMEOUT 660 COMMAND
  "$<TARGET_FILE:module_graph_scenarios>" integration.module_graph "$<TARGET_FILE:module_graph_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
foreach(snapshot_case files replace delete corrupt diamond versions invalid throw deep resources)
  goat_scenario(integration.module_snapshot.${snapshot_case} "integration;module-snapshot-migration" TIMEOUT 360 COMMAND
    "$<TARGET_FILE:module_snapshot_scenarios>" integration.module_snapshot.${snapshot_case} "$<TARGET_FILE:module_snapshot_testing>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
if(GOAT_TEST_ALLOC_FAILURE)
  set_property(TEST integration.module_snapshot.resources APPEND PROPERTY LABELS module-memory-migration)
endif()
foreach(identity_case
  identical
  information
  corrupt-unused
  versions
  vm-first
  native-first
  different-native
  corrupt-later
  fallback-missing
  extra-fallback
  mismatching-first
  hash-conflict
)
  goat_scenario(integration.module_identity.${identity_case} "integration;module-identity-serialization-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_identity_scenarios>" integration.module_identity.${identity_case} "$<TARGET_FILE:module_identity_testing>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(initialization_case normal caught early return)
  goat_scenario(integration.module_initialization.${initialization_case} "integration;module-initialization-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_initialization_scenarios>" integration.module_initialization.${initialization_case} "$<TARGET_FILE:module_initialization_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(padding 0 2 7)
  goat_scenario(integration.module_serialization.padding_${padding} "integration;module-identity-serialization-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_serialization_scenarios>" integration.module_serialization.padding_${padding} "$<TARGET_FILE:module_serialization_testing>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(initialization_case object null integer)
  goat_scenario(integration.module_initialization_errors.${initialization_case} "integration;module-initialization-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_initialization_scenarios>" integration.module_initialization_errors.${initialization_case} "$<TARGET_FILE:module_initialization_errors_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(contract_case object null integer success)
  goat_scenario(integration.module_initialization_contract.${contract_case} "integration;module-contract-exceptions-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_initialization_contract_scenarios>" integration.module_initialization_contract.${contract_case} "$<TARGET_FILE:module_initialization_contract_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(rule RANGE 26 35)
  goat_scenario(integration.module_exception_propagation.rule_${rule} "integration;module-contract-exceptions-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_exception_scenarios>" integration.module_exception_propagation.rule_${rule} "$<TARGET_FILE:module_exception_propagation_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(rule RANGE 36 40)
  goat_scenario(integration.module_incomplete_scopes.rule_${rule} "integration;module-scopes-prototypes-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_incomplete_scopes_scenarios>" integration.module_incomplete_scopes.rule_${rule} "$<TARGET_FILE:module_incomplete_scopes_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(shape RANGE 0 3)
  goat_scenario(integration.module_failed_prototypes.shape_${shape} "integration;module-scopes-prototypes-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_failed_prototypes_scenarios>" integration.module_failed_prototypes.shape_${shape} "$<TARGET_FILE:module_failed_prototypes_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(include_case
  nested
  repeat
  lexical
  private
  lazy
  expression
  arguments
  closure-include
  failed-callback
  same-content
  cycle-ready
  cycle-early-caught
  failed-repeated
  finally
  throwing-function
  unicode
  empty
  outside
  invalid
  hardlinks
  symlinks
  diagnostic-mapping
  deep
)
  goat_scenario(integration.source_include.${include_case} "integration;imports-include-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:source_include_scenarios>" integration.source_include.${include_case}
    "$<TARGET_FILE:source_include_testing>" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/test/data/module-import-execution/scenarios.json")
file(STRINGS "${PROJECT_SOURCE_DIR}/test/data/module-import-execution/scenarios.json" execution_ids REGEX "^[ ]+\"id\":")
foreach(execution_line IN LISTS execution_ids)
  string(REGEX REPLACE "^[ ]+\"id\": \"([^\"]+)\",?$" "\\1" execution_id "${execution_line}")
  goat_scenario(${execution_id} "integration;module-execution-interface-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:module_import_execution_scenarios>" "${execution_id}"
    "$<TARGET_FILE:module_import_execution_testing>" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/test/data/module-interface/scenarios.json")
file(STRINGS "${PROJECT_SOURCE_DIR}/test/data/module-interface/scenarios.json" interface_ids REGEX "^[ ]+\"id\":")
foreach(interface_line IN LISTS interface_ids)
  string(REGEX REPLACE "^[ ]+\"id\": \"([^\"]+)\",?$" "\\1" interface_id "${interface_line}")
  goat_scenario(${interface_id} "integration;module-execution-interface-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:module_interface_scenarios>" "${interface_id}"
    "$<TARGET_FILE:module_import_execution_testing>" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data"
    "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(source_case
  external-local
  external-first
  external-second
  relocation
  imported
  anonymous
  saved-failure
  unicode
  escaped-label
  frozen
)
  goat_scenario(integration.module_source_diagnostics.${source_case} "integration;module-source-diagnostics-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_source_diagnostics_scenarios>" integration.module_source_diagnostics.${source_case} "$<TARGET_FILE:module_import_execution_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
set(process_exit_cases
  arbiter
  unprepared
  prepare-race
  failed-prepare
  delayed-prepare
  fast-three
  error
  pipe-error
  write-stdout
  write-stderr
  write-both
  lock-stdout
  lock-stderr
  shared-budget
  race-00
  race-01
  race-02
  race-03
  race-04
  race-05
  race-06
  race-07
)
foreach(process_exit_case IN LISTS process_exit_cases)
  goat_scenario(integration.process_exit.${process_exit_case} "integration;process-exit-migration" TIMEOUT 120 COMMAND
    "$<TARGET_FILE:process_exit_scenarios>" "integration.process_exit.${process_exit_case}"
    "$<TARGET_FILE:process_exit_testing>" "$<TARGET_FILE:process_exit_failure_testing>" "$<TARGET_FILE:process_exit_delayed_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
  # Like the original serial runner, don't compete with other tests while measuring
  # the shared flush budget and scheduler-sensitive subsecond fast-exit bound.
  set_tests_properties(integration.process_exit.${process_exit_case} PROPERTIES RUN_SERIAL TRUE)
endforeach()
# Actual CLI descendant rendezvous uses the same cross-platform no-drain watchdog.
goat_scenario(integration.process_exit.wait-descendants "integration;process-exit-migration" TIMEOUT 120 COMMAND
  "$<TARGET_FILE:process_exit_scenarios>" integration.process_exit.wait-descendants
  "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>"
  "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
set_tests_properties(integration.process_exit.wait-descendants PROPERTIES RUN_SERIAL TRUE)
goat_scenario(integration.process_exit.stop-descendants "integration;process-exit-migration" TIMEOUT 120 COMMAND
  "$<TARGET_FILE:process_exit_scenarios>" integration.process_exit.stop-descendants
  "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>"
  "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
set_tests_properties(integration.process_exit.stop-descendants PROPERTIES RUN_SERIAL TRUE)
goat_scenario(integration.process_exit.stop-native-child "integration;process-exit-migration" TIMEOUT 120 COMMAND
  "$<TARGET_FILE:process_exit_scenarios>" integration.process_exit.stop-native-child
  "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>"
  "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
set_tests_properties(integration.process_exit.stop-native-child PROPERTIES RUN_SERIAL TRUE)
foreach(observer_case IN ITEMS observer-wait-handoff observer-without-wait)
  goat_scenario(integration.process_exit.${observer_case} "integration;process-exit-migration" TIMEOUT 120 COMMAND
    "$<TARGET_FILE:process_exit_scenarios>" integration.process_exit.${observer_case}
    "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
  set_tests_properties(integration.process_exit.${observer_case} PROPERTIES RUN_SERIAL TRUE)
endforeach()
set(module_exit_path "${PROJECT_SOURCE_DIR}/test/data/module-exit/scenarios.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${module_exit_path}")
file(STRINGS "${module_exit_path}" module_exit_lines REGEX "^[ ]+\"id\":")
foreach(module_exit_line IN LISTS module_exit_lines)
  string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" module_exit_id "${module_exit_line}")
  goat_scenario(${module_exit_id} "integration;module-exit-migration" TIMEOUT 360 COMMAND
    "$<TARGET_FILE:module_exit_scenarios>" "${module_exit_id}"
    "$<TARGET_FILE:module_import_execution_testing>" "$<TARGET_FILE:goat>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/module-exit")
endforeach()
set(module_threads_path "${PROJECT_SOURCE_DIR}/test/data/module-threads/scenarios.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${module_threads_path}")
file(STRINGS "${module_threads_path}" module_threads_lines REGEX "^[ ]+\"id\":")
foreach(module_threads_line IN LISTS module_threads_lines)
  string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" module_threads_id "${module_threads_line}")
  goat_scenario(${module_threads_id} "integration;module-threads-migration" TIMEOUT 360 COMMAND
    "$<TARGET_FILE:module_threads_scenarios>" "${module_threads_id}"
    "$<TARGET_FILE:module_import_execution_testing>" "$<TARGET_FILE:goat>"
    "$<TARGET_FILE:module_thread_lifetime_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/module-threads")
endforeach()
# One ID per legacy project or CLI case/optimizer, from the same read-only table.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/test/data/module-assignment/scenarios.json")
file(STRINGS "${PROJECT_SOURCE_DIR}/test/data/module-assignment/scenarios.json" assignment_ids REGEX "^[ ]+\"id\":")
foreach(assignment_line IN LISTS assignment_ids)
  string(REGEX REPLACE "^[ ]+\"id\": \"([^\"]+)\",?$" "\\1" assignment_id "${assignment_line}")
  goat_scenario(${assignment_id} "integration;module-assignment-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:module_assignment_scenarios>" "${assignment_id}"
    "$<TARGET_FILE:module_import_execution_testing>" "$<TARGET_FILE:goat>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
# The immutable fixture table is the single source of stable scenario IDs.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/test/data/module-access/scenarios.json")
file(STRINGS "${PROJECT_SOURCE_DIR}/test/data/module-access/scenarios.json" access_ids REGEX "^[ ]+\"id\":")
foreach(access_line IN LISTS access_ids)
  string(REGEX REPLACE "^[ ]+\"id\": \"([^\"]+)\",?$" "\\1" access_id "${access_line}")
  goat_scenario(${access_id} "integration;module-multifile-access-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:module_multifile_access_scenarios>" "${access_id}"
    "$<TARGET_FILE:module_import_execution_testing>" "$<TARGET_FILE:goat>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
goat_scenario(integration.module_imports "integration;imports-include-migration" TIMEOUT 240 COMMAND
  "$<TARGET_FILE:module_imports_scenarios>" integration.module_imports "$<TARGET_FILE:module_imports_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
goat_scenario(integration.module_files "integration;module-sources-files-migration" TIMEOUT 240 COMMAND
  "$<TARGET_FILE:module_files_scenarios>" integration.module_files "$<TARGET_FILE:module_files_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
foreach(access_case model_vm wire_files wire_declarations)
  goat_scenario(integration.module_access.${access_case} "integration;module-access-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_access_scenarios>" integration.module_access.${access_case} "$<TARGET_FILE:module_access_testing>"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
set(information_ids integration.module_information.no-network-symbols)
foreach(information_fixture information information_merge)
  set(information_path "${PROJECT_SOURCE_DIR}/test/data/module-information/${information_fixture}.json")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${information_path}")
  file(STRINGS "${information_path}" information_lines REGEX "^[ \t]*\"id\":")
  foreach(information_line IN LISTS information_lines)
    string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" information_id "${information_line}")
    list(APPEND information_ids "${information_id}")
  endforeach()
endforeach()
foreach(information_id IN LISTS information_ids)
  goat_scenario(${information_id} "integration;module-information-migration" TIMEOUT 240 COMMAND
    "$<TARGET_FILE:module_information_scenarios>" "${information_id}"
    "$<TARGET_FILE:module_json_testing>" "$<TARGET_FILE:module_writer_testing>" "${CMAKE_NM}"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data"
    "${PROJECT_SOURCE_DIR}/docs/module-format-v1/vectors")
endforeach()
foreach(corpus_control roundtrip invalid isolation integrity)
  goat_scenario(module_merge_corpus.${corpus_control} "module-merge-migration;merge-corpus" TIMEOUT 60 COMMAND
    "$<TARGET_FILE:module_merge_scenarios>" --corpus-test "${corpus_control}"
    "${PROJECT_SOURCE_DIR}/test/data/module-merge/cases.json")
endforeach()
include("${PROJECT_SOURCE_DIR}/test/data/module-merge/case-ids.cmake")
foreach(module_merge_case IN LISTS module_merge_case_ids)
  goat_scenario(integration.module_merge.${module_merge_case} "integration;module-merge-migration" TIMEOUT 120 COMMAND
    "$<TARGET_FILE:module_merge_scenarios>" "integration.module_merge.${module_merge_case}"
    "$<TARGET_FILE:goat-merge>" "$<TARGET_FILE:goat-inspect>" "${CMAKE_C_COMPILER}"
    "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/docs/module-format-v1")
endforeach()
goat_scenario(native.module_json "integration;metadata-json" TIMEOUT 200 COMMAND
  "$<TARGET_FILE:module_json_scenarios>" native.module_json "$<TARGET_FILE:module_json_testing>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
foreach(kind canonical hash)
  goat_scenario(native.module_${kind} "integration;canonical-hash" TIMEOUT 200 COMMAND
    "$<TARGET_FILE:module_canonical_hash_scenarios>" native.module_${kind} "$<TARGET_FILE:module_json_testing>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endforeach()
set(cleanup_service_cases
  channel
  retry
  lazy
  startup-missing
  startup-exit
  startup-silent
  startup-late
  startup-delayed
  normal
  owner-quit
  owner-exit
  detached-client
  invalid-native-name
  killed-owner
  dead-cleaner-0
  dead-cleaner-23
  active-compiler
  child-deadline
  cleanup-race-00
  cleanup-race-01
  cleanup-race-02
  cleanup-race-03
  cleanup-race-04
  cleanup-race-05
  cleanup-race-06
  cleanup-race-07
  launch-race-00
  launch-race-01
  launch-race-02
  launch-race-03
  launch-race-04
  launch-race-05
  launch-race-06
  launch-race-07
  busy
  permanently-busy
  parallel-lifetime
)
foreach(cleanup_service_case IN LISTS cleanup_service_cases)
  goat_scenario(integration.cleanup_service.${cleanup_service_case} "integration;process;cleanup-service-migration" TIMEOUT 180 COMMAND
    "$<TARGET_FILE:cleanup_service_scenarios>" "integration.cleanup_service.${cleanup_service_case}"
    "$<TARGET_FILE:cleanup_service_testing>" "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
set_tests_properties(integration.cleanup_service.parallel-lifetime PROPERTIES TIMEOUT 360)

# Stable aggregate ID: all 21 historical methods map to these independent C checks.
goat_suite(format.reference "format" "${CMAKE_COMMAND}"
  "-DORACLE=$<TARGET_FILE:format_oracle_testing>" "-DBINARY=$<TARGET_FILE:format_binary_testing>"
  "-DSCHEMA_TEST=$<TARGET_FILE:module_schema_generator_testing>"
  "-DGENERATOR=$<TARGET_FILE:module_schema_generator>" "-DROOT=${PROJECT_SOURCE_DIR}"
  "-DWORK=${CMAKE_BINARY_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/support/format_reference.cmake")
goat_scenario(format.schema "format;module-schema" TIMEOUT 40 COMMAND
  "$<TARGET_FILE:module_schema_generator_testing>" check "$<TARGET_FILE:module_schema_generator>"
  "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
foreach(scenario
  roundtrip
  stale
  missing
  reject-keyword
  reject-pattern
  reject-type
  reject-ref
  reject-float
  reject-duplicate
  reject-array-items
  reject-ref-siblings
  reject-zero-items
  reject-zero-length
  reject-unique-nonstrings
  reject-dependent-required
  reject-ref-cycle
  reject-lossy-source
)
  goat_scenario(format.schema.${scenario} "format;module-schema" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:module_schema_generator_testing>" "${scenario}" "$<TARGET_FILE:module_schema_generator>"
    "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
endforeach()
foreach(scenario
  check
  roundtrip
  stale
  missing
  missing-input
  reject-unicode
  reject-special
  reject-property
)
  goat_scenario(unicode.generator.${scenario} "unicode-generator" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:unicode_generator_testing>" "${scenario}" "$<TARGET_FILE:unicode_generator>"
    "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
endforeach()
if(GOAT_TEST_ALLOC_FAILURE)
  foreach(memory_case
    baseline
    persistent
    once
    after-last
    boundaries
    add-overflow
    multiply-overflow
    limit-exact
    limit-archive
    limit-root-expanded
    limit-dependency-expanded
    count20
    count24
    count28
    count32
    count36
    declared-expanded
  )
    goat_scenario(fault.module_memory.${memory_case} "fault;module-memory-migration" TIMEOUT 330 COMMAND
      "$<TARGET_FILE:module_memory_scenarios>" "fault.module_memory.${memory_case}" "$<TARGET_FILE:module_memory_testing>"
      "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
  endforeach()
endif()
goat_scenario(native.bytecode_v1 "native;standalone-bytecode" TIMEOUT 200 COMMAND
  "$<TARGET_FILE:bytecode_v1_testing>" native.bytecode_v1 "$<TARGET_FILE:goat>"
  "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
foreach(native_integrity_case IN ITEMS
  sha256-binding
  substitution
  append-corruption
  preload-constructor
)
  goat_scenario(native.native_integrity.${native_integrity_case} "native;native-integrity-migration" TIMEOUT 390 COMMAND
    "$<TARGET_FILE:native_integrity_scenarios>" "native.native_integrity.${native_integrity_case}"
    "$<TARGET_FILE:goat>" "${PROJECT_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data"
    "${PROJECT_SOURCE_DIR}/test/data/native-integrity")
endforeach()
foreach(scenario native.for native.index)
  goat_scenario(${scenario} "native;language-roundtrip" TIMEOUT 200 COMMAND
    "$<TARGET_FILE:loop_index_testing>" "${scenario}" "$<TARGET_FILE:goat>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(native_access_case IN ITEMS
  denied-none
  denied-all
  denied-compile
  retry-off
  retry-auto
  retry-required
  persisted
  compiler-fallback
  control-output
  control-report
  control-fallback
  control-bytecode
)
  goat_scenario(integration.native_access.${native_access_case} "native;native-access-libm-migration" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:native_access_scenarios>" "integration.native_access.${native_access_case}"
    "$<TARGET_FILE:goat>" "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
set(native_libm_path "${PROJECT_SOURCE_DIR}/test/data/native-libm/scenarios.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_libm_path}")
file(STRINGS "${native_libm_path}" native_libm_lines REGEX "^[ ]+\"id\":")
foreach(native_libm_line IN LISTS native_libm_lines)
  string(REGEX REPLACE ".*\"id\": \"([^\"]+)\".*" "\\1" native_libm_id "${native_libm_line}")
  goat_scenario(${native_libm_id} "native;native-access-libm-migration" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:native_libm_scenarios>" "${native_libm_id}" "$<TARGET_FILE:goat>"
    "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(native_libm_negative IN ITEMS output report host)
  goat_scenario(integration.native_libm.negative-${native_libm_negative} "native;native-access-libm-migration" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:native_libm_scenarios>" "integration.native_libm.negative-${native_libm_negative}"
    "$<TARGET_FILE:goat>" "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(native_string_case IN ITEMS
  external-sdk
  automatic-backend
  invalid-0
  invalid-1
  invalid-2
  invalid-3
  invalid-4
  invalid-5
  invalid-6
  negative-output
  negative-invalid
  negative-host
  negative-cleanup
)
  goat_scenario(integration.native_runtime_strings.${native_string_case} "native;native-strings-migration" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:native_runtime_strings_scenarios>" "integration.native_runtime_strings.${native_string_case}"
    "$<TARGET_FILE:goat>" "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
foreach(native_method_case IN ITEMS
  bounds
  types
  identity
  control-output
  control-saved-output
  control-stderr
  control-exit
  control-mode
  control-preparation
  control-bound
  control-attempts
  control-succeeded
  control-retries
  control-report-syntax
  control-policy
)
  goat_scenario(integration.native_string_methods.${native_method_case} "native;native-strings-migration" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:native_string_method_scenarios>" "integration.native_string_methods.${native_method_case}"
    "$<TARGET_FILE:goat>" "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
if(NOT WIN32 AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  goat_scenario(sanitizer.native_strings "sanitizer;native-strings-sanitizer" TIMEOUT 330 COMMAND
    "$<TARGET_FILE:native_runtime_strings_scenarios>" all "$<TARGET_FILE:goat>"
    "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data"
    -- -fsanitize=undefined -fno-sanitize-recover=all)
endif()
foreach(native_saturation_case IN ITEMS
  vm-none-off
  vm-all-off
  vm-all-auto
  vm-all-required
  persisted
  helpers-builtin
  helpers-portable
  valid-minimum
  valid-spaced_minimum
  valid-double_negation
  valid-division
  valid-order
  valid-unchanged
  invalid-0
  invalid-1
  invalid-2
  invalid-3
  invalid-4
  invalid-5
  invalid-6
  invalid-7
  control-output
  control-report
  control-input
  control-oracle
  control-host
  control-partition
  control-invalid
  control-execution
  corpus
)
  set(native_saturation_timeout 330)
  if(native_saturation_case MATCHES "^(helpers-builtin|helpers-portable|control-host)$")
    set(native_saturation_timeout 390)
  endif()
  goat_scenario(integration.native_saturation.${native_saturation_case} "native;native-saturation-migration" TIMEOUT ${native_saturation_timeout} COMMAND
    "$<TARGET_FILE:native_saturation_scenarios>" "integration.native_saturation.${native_saturation_case}"
    "$<TARGET_FILE:goat>" "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
# Derive stable IDs from the same read-only manifest consumed by the C runner.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/test/data/native/list.json")
file(READ "${PROJECT_SOURCE_DIR}/test/data/native/list.json" native_runner_manifest)
string(JSON native_runner_count LENGTH "${native_runner_manifest}")
if(native_runner_count LESS 1)
  message(FATAL_ERROR "Native functional manifest must not be empty")
endif()
math(EXPR native_runner_last "${native_runner_count} - 1")
foreach(native_runner_index RANGE 0 ${native_runner_last})
  string(JSON native_runner_name GET "${native_runner_manifest}" ${native_runner_index} name)
  goat_scenario(integration.native_functional.${native_runner_name} "native;native-runner-migration" TIMEOUT 2430 COMMAND
    "$<TARGET_FILE:native_runner_testing>" "integration.native_functional.${native_runner_name}"
    "$<TARGET_FILE:goat>" "$<TARGET_FILE:native_runner_policy_testing>"
    "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
# These tests compile the full saturation driver under a wall-clock deadline.
# Reserve both slots on two-way CI runs so competing tests cannot starve GCC.
set_tests_properties(
  integration.native_saturation.helpers-builtin
  integration.native_saturation.helpers-portable
  integration.native_functional.saturation
  PROPERTIES PROCESSORS 2
)
foreach(native_runner_policy_case IN ITEMS
  output-good
  output-missing-nul
  output-missing-newline
  output-space
  output-extra-line
  report-good
  report-mode
  report-preparation
  report-bound-zero
  report-bound-count
  report-zero-calls
  report-attempts
  report-succeeded
  report-retries
  report-missing-mode
  report-missing-preparation
  report-missing-bound
  report-missing-attempts
  report-missing-succeeded
  report-missing-retries
  report-vm-good
  report-vm-native
  continuation
  report-unicode
  report-duplicates
  manifest-validation
  manifest-builtins
  manifest-reject-check
  selection-order
  selection-unknown
)
  goat_scenario(helpers.native_runner.${native_runner_policy_case} "native;native-runner-migration" TIMEOUT 45 COMMAND
    "$<TARGET_FILE:native_runner_policy_testing>" "helpers.native_runner.${native_runner_policy_case}"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()
if(NOT WIN32)
goat_shell(native.native_library "native" check_native_library.sh $<TARGET_FILE:goat> "${CMAKE_BINARY_DIR}/ctest/native_library")
endif()
goat_shell(native.native_loader "native" check_native_loader.sh $<TARGET_FILE:goat> "${CMAKE_BINARY_DIR}/ctest/native_loader")
goat_shell(native.native_call "native" check_native_call.sh $<TARGET_FILE:goat> $<TARGET_FILE:unit_testing> "${CMAKE_BINARY_DIR}/ctest/native_call")
goat_shell(native.native_pipeline "native" check_native_pipeline.sh $<TARGET_FILE:goat> $<TARGET_FILE:unit_testing> "${CMAKE_BINARY_DIR}/ctest/native_pipeline")
goat_shell(native.native_modes "native" check_native_modes.sh $<TARGET_FILE:goat> $<TARGET_FILE:functional_testing> "${CMAKE_BINARY_DIR}/ctest/native_modes")
goat_shell(native.binary_program "native" check_binary_program.sh $<TARGET_FILE:goat> $<TARGET_FILE:functional_testing> "${CMAKE_BINARY_DIR}/ctest/binary_program")
goat_shell(native.native_abi "native" check_native_abi.sh $<TARGET_FILE:goat> "${CMAKE_BINARY_DIR}/ctest/native_abi")
goat_shell(native.c_module "native" check_c_module.sh $<TARGET_FILE:goat> "${CMAKE_BINARY_DIR}/ctest/c_module")
goat_shell(native.c_generation "native" check_c_generation.sh $<TARGET_FILE:unit_testing> "${CMAKE_BINARY_DIR}/ctest/c_generation")
# Run the performance measurement in its own directory and without competing tests.
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/ctest/native performance")
goat_scenario(integration.native_performance.benchmark "performance" PERFORMANCE TIMEOUT 2550 COMMAND
  "$<TARGET_FILE:native_performance_scenarios>" integration.native_performance.benchmark
  "$<TARGET_FILE:goat>" "${CMAKE_BINARY_DIR}/ctest/native performance" "${PROJECT_SOURCE_DIR}/test/data" --keep-work)
foreach(native_performance_case IN ITEMS control-output control-report control-timings corpus)
  goat_scenario(integration.native_performance.${native_performance_case} "native;native-performance-controls" TIMEOUT 60 COMMAND
    "$<TARGET_FILE:native_performance_scenarios>" integration.native_performance.${native_performance_case}
    "$<TARGET_FILE:goat>" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()

# These variants match the existing dedicated CI steps, not replacement coverage.
if(WIN32)
  goat_shell(native.windows_library "native;windows" check_native_windows.sh $<TARGET_FILE:goat> "${CMAKE_BINARY_DIR}/ctest/windows-library")
  goat_shell(native.windows_target "native;windows" check_windows_target.sh "${CMAKE_BINARY_DIR}/ctest/windows-target")
else()
  goat_shell(sanitizer.native_abi "sanitizer" check_native_abi.sh $<TARGET_FILE:goat> "${CMAKE_BINARY_DIR}/ctest/abi-ubsan" -fsanitize=undefined,float-cast-overflow -fno-sanitize-recover=all)
  goat_shell(sanitizer.c_generation "sanitizer" check_c_generation.sh $<TARGET_FILE:unit_testing> "${CMAKE_BINARY_DIR}/ctest/c-ubsan" -fsanitize=undefined,float-cast-overflow -fno-sanitize-recover=all)
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    goat_shell(native.abi_x87 "native;x87" check_native_abi.sh $<TARGET_FILE:goat> "${CMAKE_BINARY_DIR}/ctest/abi-x87" -mfpmath=387)
    goat_shell(native.c_generation_x87 "native;x87" check_c_generation.sh $<TARGET_FILE:unit_testing> "${CMAKE_BINARY_DIR}/ctest/c-x87" -mfpmath=387)
  endif()
endif()
goat_scenario(package.relocated "package;package-migration" TIMEOUT 1830 COMMAND
  "$<TARGET_FILE:package_scenarios>" integration.package.end-to-end
  "${CMAKE_BINARY_DIR}/packages" "$<TARGET_FILE:module_delivery_scenarios>"
  "${CMAKE_C_COMPILER}" "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}"
  --timeout-seconds 1800)
goat_scenario(integration.package.controls "package-controls" TIMEOUT 150 COMMAND
  "$<TARGET_FILE:package_scenarios>" integration.package.controls
  "${CMAKE_BINARY_DIR}/packages" "$<TARGET_FILE:module_delivery_scenarios>"
  "${CMAKE_C_COMPILER}" "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}")
# Packaging is explicit: avoid a package/runner dependency cycle.
if(NOT EXISTS "${CMAKE_BINARY_DIR}/packages")
  set_tests_properties(package.relocated PROPERTIES DISABLED TRUE)
  message(STATUS "CTest package.relocated unavailable: build the package target, then reconfigure")
endif()
find_program(GOAT_TEST_FORMAT NAMES clang-format-18)
find_program(GOAT_TEST_DOXYGEN doxygen)
find_program(GOAT_TEST_DOT dot)
goat_shell(tool.style "style" check_style.sh)
goat_shell(tool.docs "docs" check_docs.sh)
goat_shell(tool.graph "graph" check_graph.sh)
set_tests_properties(tool.graph PROPERTIES ENVIRONMENT "CC=${CMAKE_C_COMPILER};GOAT_BINARY=$<TARGET_FILE:goat>;GRAPH_SCENARIOS_BINARY=$<TARGET_FILE:graph_scenarios>;GRAPH_BUILD_ROOT=${CMAKE_BINARY_DIR}")
foreach(pair "style;GOAT_TEST_FORMAT" "docs;GOAT_TEST_DOXYGEN" "graph;GOAT_TEST_DOT")
  list(GET pair 0 suite)
  list(GET pair 1 tool)
  if(NOT ${tool})
    set_tests_properties(tool.${suite} PROPERTIES DISABLED TRUE)
    message(STATUS "CTest tool.${suite} unavailable: missing ${tool}")
  endif()
endforeach()
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
  set_tests_properties(integration.native_performance.benchmark PROPERTIES DISABLED TRUE)
  message(STATUS "CTest integration.native_performance.benchmark unavailable: configure a Release build")
endif()

set(context_cases
  same-image
  file-origin
  reexport
  relocation
  unicode
  canonical-direct
  canonical-alias
  frozen-direct
  frozen-alias
  source-direct
  source-alias
  native-alias
)
foreach(constant main dir)
  foreach(form RANGE 0 11)
    list(APPEND context_cases reserved-${constant}-${form})
  endforeach()
endforeach()
foreach(context_case IN LISTS context_cases)
  goat_scenario(integration.module_context_constants.${context_case} "integration;module-context-provenance-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:module_context_scenarios>" integration.module_context_constants.${context_case}
    "$<TARGET_FILE:module_import_execution_testing>" "$<TARGET_FILE:goat>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/src/support/context_retarget_compiler.c")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/test/data/module-provenance/scenarios.json")
file(STRINGS "${PROJECT_SOURCE_DIR}/test/data/module-provenance/scenarios.json" provenance_ids REGEX "^[ ]+\"id\":")
foreach(provenance_line IN LISTS provenance_ids)
  string(REGEX REPLACE "^[ ]+\"id\": \"([^\"]+)\",?$" "\\1" provenance_id "${provenance_line}")
  goat_scenario(${provenance_id} "integration;module-context-provenance-migration" TIMEOUT 150 COMMAND
    "$<TARGET_FILE:module_function_provenance_scenarios>" "${provenance_id}"
    "$<TARGET_FILE:module_import_execution_testing>" "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()

# Cross-libc acceptance requires externally produced real glibc/musl pairs.
# Controls remain applicable on Linux and all Windows compiler profiles.
set(GOAT_LIBC_DELIVERY_DIRECTORY "" CACHE PATH "Real glibc/musl pair for explicit acceptance")
set(GOAT_LIBC_DELIVERY_FAMILY "glibc" CACHE STRING "Actual linked libc: glibc or musl")
set(module_musl_cases controls)
if(GOAT_LIBC_DELIVERY_DIRECTORY AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  list(APPEND module_musl_cases produce verify)
endif()
set(module_musl_destination_args)
if(GOAT_LIBC_DELIVERY_DIRECTORY)
  list(APPEND module_musl_destination_args --destination "${GOAT_LIBC_DELIVERY_DIRECTORY}")
endif()
foreach(musl_case IN LISTS module_musl_cases)
  goat_scenario(integration.module_musl.${musl_case} "integration;module-musl-migration" TIMEOUT 960 COMMAND
    "$<TARGET_FILE:module_musl_scenarios>" "integration.module_musl.${musl_case}"
    "$<TARGET_FILE:goat>" "$<TARGET_FILE:goat-inspect>" "$<TARGET_FILE:goat-merge>"
    "$<TARGET_FILE:module_native_testing>" "${CMAKE_C_COMPILER}" "${GOAT_LIBC_DELIVERY_FAMILY}"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1"
    ${module_musl_destination_args})
endforeach()
if(GOAT_LIBC_DELIVERY_DIRECTORY AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set_tests_properties(integration.module_musl.verify PROPERTIES DEPENDS integration.module_musl.produce)
endif()
if(NOT GOAT_LIBC_DELIVERY_DIRECTORY OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(module_musl_skip "SKIP: real paired libc artifacts are supplied by the native musl CI job")
  else()
    set(module_musl_skip "SKIP: Linux glibc/musl native execution is unsupported on this platform")
  endif()
  foreach(musl_phase IN ITEMS produce verify)
    add_test(NAME integration.module_musl.${musl_phase} COMMAND "${CMAKE_COMMAND}" -E echo "${module_musl_skip}")
    set_tests_properties(integration.module_musl.${musl_phase} PROPERTIES
      LABELS "integration;module-musl-migration" SKIP_REGULAR_EXPRESSION "SKIP:" TIMEOUT 10)
  endforeach()
endif()

# This count protects the transitional CI replacement against dropped registrations.
get_property(goat_registered_suites DIRECTORY PROPERTY TESTS)
set(goat_integration_count 0)
foreach(suite IN LISTS goat_registered_suites)
  if(suite MATCHES "^integration\\.")
    math(EXPR goat_integration_count "${goat_integration_count} + 1")
  endif()
endforeach()
math(EXPR goat_expected_integration_count "1975 + ${native_runner_count}")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  math(EXPR goat_expected_integration_count "${goat_expected_integration_count} + 28")
endif()
if(NOT goat_integration_count EQUAL goat_expected_integration_count)
  message(FATAL_ERROR "Expected ${goat_expected_integration_count} integration scenarios (including four native retry cases); found ${goat_integration_count}")
endif()
# Read-only frozen integrity check; ordinary consumers never generate inputs.
# Keep the original CTest names as aliases for the reference-input checks.
goat_scenario(tool.python-frozen-samples "tool;frozen-samples" TIMEOUT 60 COMMAND
  "$<TARGET_FILE:frozen_samples>" --check --data "${PROJECT_SOURCE_DIR}/test/data/python-samples")
goat_scenario(tool.python-frozen-samples-self-test "tool;frozen-samples" TIMEOUT 180 COMMAND
  "$<TARGET_FILE:frozen_samples>" --self-test --data "${PROJECT_SOURCE_DIR}/test/data/python-samples"
  --build "${CMAKE_BINARY_DIR}")

# Check saturation values and confirm that corrupted reference calculations are detected.
foreach(scenario parity reject-value reject-sign reject-clamp)
  goat_scenario(framework.integer-oracle.${scenario} "integer-oracle" TIMEOUT 30 COMMAND
    "$<TARGET_FILE:integer_oracle_testing>" "${scenario}"
    "${PROJECT_SOURCE_DIR}/test/data/integer-oracle/python-results.tsv")
endforeach()
if(TARGET integer_oracle_ubsan_testing)
  goat_scenario(framework.integer-oracle.ubsan "integer-oracle;sanitizer" TIMEOUT 30 COMMAND
    "$<TARGET_FILE:integer_oracle_ubsan_testing>" parity
    "${PROJECT_SOURCE_DIR}/test/data/integer-oracle/python-results.tsv")
endif()

# Compare JSON validation and canonical bytes with the independent schema-driven implementation.
foreach(scenario
  strict_json
  canonical_bytes
  shapes
  gmod
  constants
  facts_normalization
  summaries
  summary_consistency
  dependency_versions
  hash_projection
  target
  guard_intersections
  normalization_preserves_distinctions
  hash_excludes_native_but_validates_it
  native_envelope
  edge_cases
  vectors
  metadata_edges
  target_edges
  guard_edges
  reference-artifacts
)
  goat_scenario(format.oracle.${scenario} "format-oracle" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:format_oracle_testing>" "${scenario}" "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endforeach()
foreach(mutant corrupt-output accept-invalid)
  goat_scenario(format.oracle.reject-${mutant} "format-oracle" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:format_oracle_testing>" all "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json"
    "${mutant}")
  set_tests_properties(format.oracle.reject-${mutant} PROPERTIES WILL_FAIL TRUE)
endforeach()
if(TARGET format_oracle_ubsan_testing)
  goat_scenario(format.oracle.ubsan "format-oracle;sanitizer" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:format_oracle_ubsan_testing>" all "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endif()

# Check bytecode, ZIP, hashes and declarations against fixed reference files.
foreach(scenario bytecode modules fixtures vectors zip)
  goat_scenario(format.binary.${scenario} "format-oracle;format-binary" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:format_binary_testing>" "${scenario}" "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endforeach()
foreach(mutant corrupt-output accept-invalid)
  goat_scenario(format.binary.reject-${mutant} "format-oracle;format-binary" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:format_binary_testing>" all "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json" "${mutant}")
  set_tests_properties(format.binary.reject-${mutant} PROPERTIES WILL_FAIL TRUE)
endforeach()
if(TARGET format_binary_ubsan_testing)
  goat_scenario(format.binary.ubsan "format-oracle;format-binary;sanitizer" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:format_binary_ubsan_testing>" all "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/docs/module-format-v1/schema-source.json")
endif()

# Check inspector report parsing against recorded executions.
foreach(scenario parity parsing)
  goat_scenario(helpers.inspect.${scenario} "migration-helpers" TIMEOUT 40 COMMAND
    "$<TARGET_FILE:inspect_report_testing>" "${scenario}" "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/inspect-report/cases.json"
    "${PROJECT_SOURCE_DIR}/docs/module-format-v1/inspect-report.schema.json"
    "${PROJECT_SOURCE_DIR}/docs/module-format-v1")
endforeach()
goat_scenario(helpers.inspect.reject-mutant "migration-helpers" TIMEOUT 40 COMMAND
  "$<TARGET_FILE:inspect_report_testing>" parity "${CMAKE_BINARY_DIR}"
  "${PROJECT_SOURCE_DIR}/test/data" "${PROJECT_SOURCE_DIR}/test/data/inspect-report/cases.json"
  "${PROJECT_SOURCE_DIR}/docs/module-format-v1/inspect-report.schema.json"
  "${PROJECT_SOURCE_DIR}/docs/module-format-v1" accept-invalid)
set_tests_properties(helpers.inspect.reject-mutant PROPERTIES WILL_FAIL TRUE)
foreach(scenario
  real
  compile-failure
  capture
  environment
  mismatch
  expected-crlf
  invalid-utf8
  missing-diagnostic
  unexpected-success
  unexpected-failure
  invalid-path
)
  goat_scenario(helpers.execution.${scenario} "migration-helpers" TIMEOUT 90 COMMAND
    "$<TARGET_FILE:module_execution_testing>" "${scenario}" "${CMAKE_BINARY_DIR}"
    "${PROJECT_SOURCE_DIR}/test/data" "$<TARGET_FILE:module_import_execution_testing>")
endforeach()

foreach(scenario native.characters native.unicode native.interactive)
  goat_scenario(${scenario} "native;unicode-interactive" TIMEOUT 200 COMMAND
    "$<TARGET_FILE:unicode_interactive_testing>" "${scenario}" "$<TARGET_FILE:goat>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()

foreach(timed_execution_case IN ITEMS
  clock
  success
  nonzero
  boundary
  duration
  truncate-out
  truncate-err
  timeout
  crash
  start-error
  null-clock
  cleanup-failure
  descendant-exit
  descendant-timeout
)
  goat_scenario(framework.timed-execution.${timed_execution_case} "scenario-execution;native-performance-controls" TIMEOUT 30 COMMAND
    "$<TARGET_FILE:timed_execution_testing>" "${timed_execution_case}"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()

# Verify the bytes and manifest used by the reference-input tests.
goat_scenario(tool.frozen-samples "tool;frozen-samples-c;migration-cleanup" TIMEOUT 60 COMMAND
  "$<TARGET_FILE:frozen_samples>" --check --data "${PROJECT_SOURCE_DIR}/test/data/python-samples")
goat_scenario(tool.frozen-samples-self-test "tool;frozen-samples-c;migration-cleanup" TIMEOUT 180 COMMAND
  "$<TARGET_FILE:frozen_samples>" --self-test --data "${PROJECT_SOURCE_DIR}/test/data/python-samples"
  --build "${CMAKE_BINARY_DIR}")

goat_scenario(format.vectors "format;format-vectors;migration-cleanup" TIMEOUT 60 COMMAND
  "$<TARGET_FILE:format_vectors>" --check --root "${PROJECT_SOURCE_DIR}")
goat_scenario(format.vectors.controls "format;format-vectors;migration-cleanup" TIMEOUT 180 COMMAND
  "${CMAKE_COMMAND}" "-DGENERATOR=$<TARGET_FILE:format_vectors>" "-DROOT=${PROJECT_SOURCE_DIR}"
  "-DWORK=${CMAKE_BINARY_DIR}" -P "${PROJECT_SOURCE_DIR}/test/support/format_vectors_controls.cmake")

foreach(operator_case
  lookup
  receiver
  continuation
  unwind
  nested
  builtin
  lexical
  lifetime
  builtin-gc
  result-trace
  builtin-policy
  failed-file
)
  goat_suite(component.operator_dispatch.${operator_case} "component;operator-dispatch"
    "$<TARGET_FILE:operator_dispatch_testing>" "${operator_case}")
endforeach()

foreach(operator_case conservative logical update runtime builtin mutation switch polymorphic)
  goat_suite(component.operator_analysis.${operator_case} "component;operator-analysis"
    "$<TARGET_FILE:operator_analysis_testing>" "${operator_case}")
endforeach()

foreach(operator_case
  matrix
  arity
  values
  order
  invalid
  access
  updates
  continuation
  cleanup
  builtin
  lifetime
  builtin-regression
)
  goat_suite(component.operator_arithmetic.${operator_case} "component;operator-arithmetic"
    "$<TARGET_FILE:operator_arithmetic_testing>" "${operator_case}")
endforeach()

foreach(operator_case IN ITEMS
  matrix
  fallback
  invalid
  lookup
  access
  independent
  truth
  identity
  order
  continuation
  lifetime
  builtin
  builtin-regression
)
  goat_suite(component.operator_comparison.${operator_case} "component;operator-comparison"
    "$<TARGET_FILE:operator_comparison_testing>" "${operator_case}")
endforeach()

foreach(operator_case IN ITEMS
  matrix
  fallback
  lookup
  access
  order
  invalid
  continuation
  lifetime
  builtin
  failed-file
  wire
)
  goat_suite(component.operator_logical.${operator_case} "component;operator-logical"
    "$<TARGET_FILE:operator_logical_testing>" "${operator_case}")
endforeach()

foreach(operator_case IN ITEMS
  matrix
  order
  mutation
  analysis
  module
  fallback
  lookup
  continuation
  lifetime
  failed-file
  wire
)
  goat_suite(component.operator_index.${operator_case} "component;operator-index"
    "$<TARGET_FILE:operator_index_testing>" "${operator_case}")
endforeach()

foreach(operator_case IN ITEMS
  matrix
  order
  mutation
  updates
  early
  invalid
  unwind
  continuation
  builtin
  analysis
)
  goat_suite(component.operator_update.${operator_case} "component;operator-update"
    "$<TARGET_FILE:operator_update_testing>" "${operator_case}")
endforeach()

foreach(operator_case matrix order property bypass lookup lifetime continuation failed-file)
  goat_suite(component.operator_call.${operator_case} "component;operator-call"
    "$<TARGET_FILE:operator_call_testing>" "${operator_case}")
endforeach()

foreach(frame_case
  temporaries
  mixed
  unwind
  escape
  trace
  strict-bool
  recursion
  method-gc
  published-finally
  method-recursion
  method-unwind
  init-vm
  init-method
  init-caller
  init-static
  init-validation
  init-return
  init-unwind
  init-trace
  init-direct-trace
  init-cancel-direct
  init-backend-direct
  init-cancel
  init-snapshot
  init-gc-closure
  init-gc-exception
  init-gc-reentrant
  no-replay
  nested-closure
  lazy
  lazy-error
  lazy-thread
  host-cancel
  cancel-backend
)
  goat_suite(component.vm_frame.${frame_case} "component;vm-frame"
    "$<TARGET_FILE:vm_frame_testing>" "${frame_case}")
  goat_suite(core.gc_vm_frame.${frame_case} "core;gc-boundary;vm-frame"
    "$<TARGET_FILE:vm_frame_testing>" "${frame_case}" runtime)
endforeach()

foreach(operator_case
  arithmetic
  comparison
  logical
  index
  call
  callable
  unwind
  examples
  composition
  init-modes
  init-trace
)
  goat_scenario(native.operators.${operator_case} "native;native-operators;language-roundtrip" TIMEOUT 200 COMMAND
    "$<TARGET_FILE:native_operator_testing>" "native.operators.${operator_case}" "$<TARGET_FILE:goat>"
    "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
endforeach()

foreach(operator_case semantics trace initializer)
  foreach(optimization optimized unoptimized)
    goat_scenario(module.operators.${operator_case}.${optimization}
      "module;module-operators;language-roundtrip" TIMEOUT 200 COMMAND
      "$<TARGET_FILE:module_operator_scenarios>" "module.operators.${operator_case}.${optimization}"
      "$<TARGET_FILE:goat>" "${CMAKE_BINARY_DIR}" "${PROJECT_SOURCE_DIR}/test/data")
  endforeach()
endforeach()

# Group operator and argument tests under a common CTest label.
# Preserve existing labels so Linux and Windows CI continue running these tests.
get_property(operator_tests DIRECTORY PROPERTY TESTS)
foreach(operator_test IN LISTS operator_tests)
  if(operator_test MATCHES "^(component[.]operator_|component[.]vm_frame[.]|native[.]operators[.]|native[.]index$|integration[.]module_dispatch[.]actual-vector[.]|module[.]operators[.]|core[.](unit|analysis|functional)$)")
    set_property(TEST ${operator_test} APPEND PROPERTY LABELS operator-overloading)
  endif()
endforeach()

foreach(init_snapshot_case order lexical validation ownership depth)
  goat_suite(component.init_snapshot.${init_snapshot_case} "component;init-snapshot"
    "$<TARGET_FILE:init_snapshot_testing>" "${init_snapshot_case}")
endforeach()

goat_suite(native.string_builder "native;string-builder" "${CMAKE_COMMAND}"
  "-DGOAT=$<TARGET_FILE:goat>" "-DDATA=${PROJECT_SOURCE_DIR}/test/data/functional"
  "-DWORK=${CMAKE_BINARY_DIR}/ctest-string-builder"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/string_builder_modes.cmake")

goat_suite(core.string_builder "core;string-builder" $<TARGET_FILE:unit_testing> --string-builder-tests)
goat_suite(core.gc_sweep "core;gc-sweep" $<TARGET_FILE:unit_testing> --gc-sweep-tests)
goat_suite(core.gc_mark "core;gc-mark" $<TARGET_FILE:unit_testing> --gc-mark-tests)
goat_suite(core.gc_release "core;gc-release" $<TARGET_FILE:unit_testing> --gc-release-tests)
goat_suite(core.gc_roots "core;gc-roots" $<TARGET_FILE:unit_testing> --gc-root-tests)
goat_suite(core.gc_pools "core;integration;gc-pools" $<TARGET_FILE:unit_testing> --gc-pool-tests)
goat_suite(core.gc_stats "core;integration;gc-stats" $<TARGET_FILE:unit_testing> --gc-stats-tests)
goat_suite(core.gc_controlled_boundary "core;integration;gc-boundary"
  $<TARGET_FILE:unit_testing> --gc-boundary-tests)
foreach(mode join no-join)
  goat_suite(core.thread_memory.${mode} "core;integration;module-threads-migration;thread-retention"
    "$<TARGET_FILE:module_thread_lifetime_testing>"
    "${PROJECT_SOURCE_DIR}/test/data/gc-thread-memory/stress.goat" "${mode}")
endforeach()
goat_suite(core.thread_memory.unobserved "core;integration;module-threads-migration;thread-retention"
  "$<TARGET_FILE:module_thread_lifetime_testing>"
  "${PROJECT_SOURCE_DIR}/test/data/gc-thread-memory/unobserved.goat" "unobserved")
goat_suite(core.thread_memory.publication "core;integration;module-threads-migration;thread-retention"
  "$<TARGET_FILE:module_thread_lifetime_testing>"
  "${PROJECT_SOURCE_DIR}/test/data/gc-thread-memory/publication.goat" "publication")
goat_suite(core.thread_memory.queued "core;integration;module-threads-migration;thread-retention"
  "$<TARGET_FILE:module_thread_lifetime_testing>"
  "${PROJECT_SOURCE_DIR}/test/data/gc-thread-memory/queued.goat" "queued")
goat_suite(core.gc_refcounts "core;gc-refcounts" $<TARGET_FILE:unit_testing> --gc-refcount-tests)

goat_suite(core.gc_ownership "core;gc-ownership" $<TARGET_FILE:unit_testing> --gc-ownership-tests)

goat_suite(core.gc_dispatch "core;integration;gc-boundary" $<TARGET_FILE:gc_dispatch_testing>)

foreach(mode
  parked-return
  parked-exception
  joined-return
  joined-exception
  published-return
  published-exception
  mixed-return
  mixed-exception
  withdrawn-return
  withdrawn-exception
  republished-return
  republished-exception
  args-published-return
  args-published-exception
  args-mixed-return
  args-mixed-exception
  nested-args-published-return
  nested-args-published-exception
  nested-args-mixed-return
  nested-args-mixed-exception
  method-nested-args-published-return
  method-nested-args-published-exception
  method-nested-args-mixed-return
  method-nested-args-mixed-exception
)
  goat_suite(core.gc_dispatch.${mode} "core;integration;gc-boundary"
    $<TARGET_FILE:gc_dispatch_testing> ${mode})
  set_tests_properties(core.gc_dispatch.${mode} PROPERTIES TIMEOUT 30)
endforeach()

foreach(scalar_case alias substring copy failure retry host-exception host-bad-status)
  foreach(lock_depth 0 2)
    goat_suite(core.gc_scalar_native.${scalar_case}.${lock_depth} "core;gc-boundary;native-scalar"
      "$<TARGET_FILE:gc_scalar_native_testing>" "$<TARGET_FILE:gc_scalar_native_fixture>"
      "${scalar_case}" "${lock_depth}")
  endforeach()
endforeach()

goat_suite(core.gc_protocol "core;gc-boundary" "$<TARGET_FILE:gc_protocol_testing>")

set_tests_properties(core.gc_protocol PROPERTIES TIMEOUT 30)

goat_suite(core.gc_runtime "core;integration;gc-boundary" "$<TARGET_FILE:gc_runtime_testing>")
set_tests_properties(core.gc_runtime PROPERTIES TIMEOUT 30)

foreach(scalar_case alias substring copy failure retry host-exception host-bad-status)
  foreach(lock_depth 0 2)
    goat_suite(core.gc_runtime_native.${scalar_case}.${lock_depth} "core;gc-boundary;native-scalar"
      "$<TARGET_FILE:gc_scalar_native_testing>" "$<TARGET_FILE:gc_scalar_native_fixture>"
      "${scalar_case}" "${lock_depth}" runtime)
  endforeach()
endforeach()

foreach(scalar_case alias substring copy failure retry host-exception host-bad-status)
  goat_suite(core.gc_native_wait.${scalar_case} "core;gc-boundary;native-scalar"
    "$<TARGET_FILE:gc_scalar_native_testing>" "$<TARGET_FILE:gc_scalar_native_fixture>"
    "${scalar_case}" 0 runtime-workers)
  set_tests_properties(core.gc_native_wait.${scalar_case} PROPERTIES TIMEOUT 30)
endforeach()

foreach(io_case print println input eof invalid)
  foreach(call_kind direct method startup initializer)
    goat_suite(core.gc_io.${io_case}.${call_kind} "core;gc-boundary;integration"
      "$<TARGET_FILE:gc_io_testing>" "${io_case}" "${call_kind}")
    set_tests_properties(core.gc_io.${io_case}.${call_kind} PROPERTIES TIMEOUT 30)
  endforeach()
endforeach()

foreach(scalar_case alias substring copy failure retry host-exception host-bad-status)
  goat_suite(core.gc_native_startup.${scalar_case} "core;gc-boundary;native-scalar"
    "$<TARGET_FILE:gc_scalar_native_testing>" "$<TARGET_FILE:gc_scalar_native_fixture>"
    "${scalar_case}" 0 runtime-startup)
  set_tests_properties(core.gc_native_startup.${scalar_case} PROPERTIES TIMEOUT 30)
endforeach()

foreach(init_case
  success
  failure
  workers-success
  workers-failure
  recursive-success
  recursive-failure
  entry-success
  entry-failure
  property-read-success
  property-read-failure
  property-write-success
  property-write-failure
  property-check-success
  property-check-failure
  property-inherited-read-success
  property-inherited-read-failure
  property-inherited-write-success
  property-inherited-write-failure
  property-inherited-check-success
  property-inherited-check-failure
  property-inherited-shadow-read-success
  property-inherited-shadow-read-failure
  property-inherited-shadow-write-success
  property-inherited-shadow-write-failure
  property-inherited-shadow-check-success
  property-inherited-shadow-check-failure
  bound-capture-read-success
  bound-capture-read-failure
  bound-capture-write-success
  bound-capture-write-failure
  bound-capture-check-success
  bound-capture-check-failure
  bound-lexical-read-success
  bound-lexical-read-failure
  bound-lexical-write-success
  bound-lexical-write-failure
  bound-lexical-check-success
  bound-lexical-check-failure
  bound-capture-heap-success
  bound-capture-heap-failure
  bound-lexical-heap-success
  bound-lexical-heap-failure
  operator-add-success
  operator-add-failure
  operator-unary-success
  operator-unary-failure
  operator-not-success
  operator-not-failure
  operator-and-success
  operator-and-failure
  operator-or-success
  operator-or-failure
  operator-less-success
  operator-less-failure
  operator-opposite-success
  operator-opposite-failure
  operator-index-success
  operator-index-failure
  operator-setter-success
  operator-setter-failure
  operator-fallback-success
  operator-fallback-failure
  operator-fallback-write-success
  operator-fallback-write-failure
  origin-direct-success
  origin-direct-failure
  origin-method-success
  origin-method-failure
  origin-operator-success
  origin-operator-failure
  origin-callable-success
  origin-callable-failure
  origin-startup-success
  origin-startup-failure
  origin-builtin-success
  origin-builtin-failure
  observation-str-stable-success
  observation-str-stable-failure
  observation-str-remove-success
  observation-str-remove-failure
  observation-format-stable-success
  observation-format-stable-failure
  observation-format-remove-success
  observation-format-remove-failure
  observation-method-stable-success
  observation-method-stable-failure
  observation-method-remove-success
  observation-method-remove-failure
  observation-print-stable-success
  observation-print-stable-failure
  observation-print-remove-success
  observation-print-remove-failure
  observation-println-stable-success
  observation-println-stable-failure
  observation-println-remove-success
  observation-println-remove-failure
)
  goat_suite(core.gc_module_initialization.${init_case} "core;gc-boundary;integration"
    "$<TARGET_FILE:gc_module_initialization_testing>" "${init_case}")
  set_tests_properties(core.gc_module_initialization.${init_case} PROPERTIES TIMEOUT 30)
endforeach()

# Remaining container serialization paths, including operator forms.
foreach(serialization_case
  object-string-add
  object-char-add
  object-append
  array
  detached
  separator
  char-separator
  string-add
  char-add
  append
  builder-add
  shift
  compound
  self
)
  foreach(graph_mode stable remove)
    foreach(outcome success failure)
      set(case_name "observation-serialize-${serialization_case}-${graph_mode}-${outcome}")
      goat_suite(core.gc_module_initialization.${case_name} "core;gc-boundary;integration"
        "$<TARGET_FILE:gc_module_initialization_testing>" "${case_name}")
      set_tests_properties(core.gc_module_initialization.${case_name} PROPERTIES TIMEOUT 30)
    endforeach()
  endforeach()
endforeach()

foreach(copy_mode clone flat)
  foreach(copy_call method detached)
    foreach(copy_result success failure)
      goat_suite(core.gc_module_initialization.copying-${copy_mode}-${copy_call}-${copy_result} "core;gc-boundary;integration"
        "$<TARGET_FILE:gc_module_initialization_testing>" "copying-${copy_mode}-${copy_call}-${copy_result}")
      set_tests_properties(core.gc_module_initialization.copying-${copy_mode}-${copy_call}-${copy_result} PROPERTIES TIMEOUT 30)
      if(copy_mode STREQUAL "flat")
        goat_suite(core.gc_module_initialization.copying-flat-${copy_call}-remove-${copy_result} "core;gc-boundary;integration"
          "$<TARGET_FILE:gc_module_initialization_testing>" "copying-flat-${copy_call}-remove-${copy_result}")
        set_tests_properties(core.gc_module_initialization.copying-flat-${copy_call}-remove-${copy_result} PROPERTIES TIMEOUT 30)
      endif()
    endforeach()
  endforeach()
endforeach()

goat_suite(core.gc_embedding "core;integration;gc-boundary" "$<TARGET_FILE:gc_runtime_testing>" embedding)
set_tests_properties(core.gc_embedding PROPERTIES TIMEOUT 30)

foreach(mode vm native native-error)
  goat_suite(core.gc_acceptance.${mode} "core;integration;gc-boundary" "$<TARGET_FILE:gc_acceptance_testing>" ${mode})
  set_tests_properties(core.gc_acceptance.${mode} PROPERTIES TIMEOUT 90)
endforeach()

# One acceptance selection for Debug/Release on every supported CI platform.
get_property(gc_acceptance_tests DIRECTORY PROPERTY TESTS)
foreach(suite IN LISTS gc_acceptance_tests)
  if(suite MATCHES "^core[.]gc_|^core[.]thread_memory[.]|^component[.]init_snapshot[.]")
    set_property(TEST ${suite} APPEND PROPERTY LABELS gc-acceptance)
  endif()
endforeach()

foreach(mode
  formula
  accounting
  deferred
  vm
  no-stats
  module
  native
  disabled
  pressure
  pressure-vm
  pressure-native
  pressure-no-stats
)
  goat_suite(core.gc_policy.${mode} "core;integration;gc-boundary;gc-acceptance" "$<TARGET_FILE:gc_policy_testing>" ${mode})
  set_tests_properties(core.gc_policy.${mode} PROPERTIES TIMEOUT 30)
endforeach()

foreach(gc_cli_mode source repl)
  if(gc_cli_mode STREQUAL "repl")
    set(gc_cli_input "session.txt")
  else()
    set(gc_cli_input "cycles.goat")
  endif()
  add_test(NAME core.gc_cli.${gc_cli_mode} COMMAND gc_cli_testing ${gc_cli_mode}
    "${PROJECT_SOURCE_DIR}/test/data/gc-runtime/${gc_cli_input}")
  set_tests_properties(core.gc_cli.${gc_cli_mode} PROPERTIES
    LABELS "core;integration;gc-acceptance" TIMEOUT 90)
endforeach()

add_test(NAME core.gc_cli.native COMMAND gc_cli_testing native
  "${PROJECT_SOURCE_DIR}/test/data/gc-runtime/cycles.goat" "${CMAKE_C_COMPILER}")
set_tests_properties(core.gc_cli.native PROPERTIES LABELS "core;integration;gc-acceptance" TIMEOUT 180)

configure_file("${PROJECT_SOURCE_DIR}/test/data/gc-runtime/cycles.goat"
  "${PROJECT_BINARY_DIR}/gc-cli-cycles.goat" COPYONLY)
add_test(NAME core.gc_cli.compile COMMAND goat "${PROJECT_BINARY_DIR}/gc-cli-cycles.goat" --compile)
set_tests_properties(core.gc_cli.compile PROPERTIES FIXTURES_SETUP gc_cli_archive
  LABELS "core;integration;gc-acceptance" TIMEOUT 90)
add_test(NAME core.gc_cli.archive COMMAND gc_cli_testing source "${PROJECT_BINARY_DIR}/gc-cli-cycles.gbin")
set_tests_properties(core.gc_cli.archive PROPERTIES FIXTURES_REQUIRED gc_cli_archive
  LABELS "core;integration;gc-acceptance" TIMEOUT 90)

if(GOAT_TEST_ALLOC_FAILURE)
  foreach(oom_case worklist roots array host-alloc host native locked-stderr calloc)
    foreach(failure 0 1)
      add_test(NAME fault.gc_oom.${oom_case}.${failure} COMMAND "${CMAKE_COMMAND}"
        "-DHOST=$<TARGET_FILE:gc_oom_testing>" "-DCASE=${oom_case}" "-DFAIL=${failure}"
        -P "${PROJECT_SOURCE_DIR}/test/support/gc_oom_check.cmake")
      set_tests_properties(fault.gc_oom.${oom_case}.${failure} PROPERTIES
        LABELS "fault;gc-oom;module-memory-migration" TIMEOUT 20)
    endforeach()
  endforeach()
endif()

if(GOAT_TEST_ALLOC_FAILURE AND UNIX)
  add_test(NAME fault.gc_oom.full-stderr COMMAND "${CMAKE_COMMAND}"
    "-DHOST=$<TARGET_FILE:gc_oom_testing>" -DCASE=full-stderr -DFAIL=1
    -P "${PROJECT_SOURCE_DIR}/test/support/gc_oom_check.cmake")
  set_tests_properties(fault.gc_oom.full-stderr PROPERTIES
    LABELS "fault;gc-oom;module-memory-migration" TIMEOUT 20)
endif()

if(GOAT_TEST_ALLOC_FAILURE)
  foreach(failure 0 1)
    add_test(NAME fault.gc_oom.no-watchdog.${failure} COMMAND "${CMAKE_COMMAND}"
      "-DHOST=$<TARGET_FILE:gc_oom_no_watchdog_testing>" -DCASE=host-alloc "-DFAIL=${failure}"
      -DNO_DIAGNOSTIC=ON -P "${PROJECT_SOURCE_DIR}/test/support/gc_oom_check.cmake")
    set_tests_properties(fault.gc_oom.no-watchdog.${failure} PROPERTIES
      LABELS "fault;gc-oom;module-memory-migration" TIMEOUT 20)
  endforeach()
endif()

foreach(stress_mode stress-compare stress-native stress-pressure)
  add_test(NAME core.gc_policy.${stress_mode} COMMAND gc_policy_testing ${stress_mode})
  set_tests_properties(core.gc_policy.${stress_mode} PROPERTIES
    LABELS "core;integration;gc-acceptance;gc-stress" TIMEOUT 180)
endforeach()

goat_suite(core.gc_startup_roots "core;gc-acceptance;gc-roots" $<TARGET_FILE:unit_testing> --gc-startup-root-tests)

# Disjoint bounded groups; the manifest independently guards against lost coverage.
get_property(gc_final_tests DIRECTORY PROPERTY TESTS)
foreach(suite IN LISTS gc_final_tests)
  get_property(labels TEST ${suite} PROPERTY LABELS)
  if("gc-acceptance" IN_LIST labels)
    if(NOT "gc-stress" IN_LIST labels)
      set_property(TEST ${suite} APPEND PROPERTY LABELS gc-regression)
    endif()
    get_property(timeout TEST ${suite} PROPERTY TIMEOUT)
    if(NOT timeout OR timeout GREATER 180)
      set_tests_properties(${suite} PROPERTIES TIMEOUT 180)
    endif()
  endif()
endforeach()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(control_case ok eintr eof signal short send-error receive-error launch-error child-signal)
    add_test(NAME integration.child_control.${control_case} COMMAND child_control_testing ${control_case})
    set_tests_properties(integration.child_control.${control_case} PROPERTIES
      LABELS "integration;child-process-migration;child-control" TIMEOUT 15)
  endforeach()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(control_case ok eintr eof signal short send-error receive-error launch-error)
    add_test(NAME integration.child_control.service-${control_case}
      COMMAND child_control_testing ${control_case} service)
    set_tests_properties(integration.child_control.service-${control_case} PROPERTIES
      LABELS "integration;child-process-migration;child-control" TIMEOUT 15)
  endforeach()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(startup_case ok missing exit timeout magic type path body)
    add_test(NAME integration.child_control.startup-${startup_case}
      COMMAND child_control_testing ${startup_case} startup)
    set_tests_properties(integration.child_control.startup-${startup_case} PROPERTIES
      LABELS "integration;child-process-migration;child-control" TIMEOUT 15)
  endforeach()
endif()

foreach(observe_case running missing exited)
  add_test(NAME integration.child_observation.${observe_case}
    COMMAND cleanup_service_testing observe ${observe_case})
  set_tests_properties(integration.child_observation.${observe_case} PROPERTIES
    LABELS "integration;cleanup-service-migration;child-control" TIMEOUT 15)
endforeach()
