# Copyright 2026 Ivan Kniazkov
# Distributed under the MIT license; see LICENSE.txt.

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.18)
  project(goat_extension_abi_test C)
  set(CMAKE_C_STANDARD 11)
  set(CMAKE_C_STANDARD_REQUIRED ON)
  enable_testing()
  if(NOT GOAT_INCLUDE_DIR)
    message(FATAL_ERROR "Set GOAT_INCLUDE_DIR to the SDK include directory")
  endif()
  include_directories("${GOAT_INCLUDE_DIR}")
endif()

# Build each image independently. No fixture or host links the Goat VM.
foreach(variant IN ITEMS empty init state frozen)
  add_library(extension_abi_${variant} SHARED ${variant}.c)
  set_target_properties(extension_abi_${variant} PROPERTIES C_VISIBILITY_PRESET hidden)
endforeach()
add_executable(extension_abi_testing check.c)
target_link_libraries(extension_abi_testing PRIVATE ${CMAKE_DL_LIBS})
add_dependencies(extension_abi_testing extension_abi_empty extension_abi_init extension_abi_state extension_abi_frozen)
add_test(NAME extension.abi.v1 COMMAND extension_abi_testing
  "$<TARGET_FILE:extension_abi_empty>" "$<TARGET_FILE:extension_abi_init>"
  "$<TARGET_FILE:extension_abi_state>" "$<TARGET_FILE:extension_abi_frozen>")
set_tests_properties(extension.abi.v1 PROPERTIES LABELS "integration;extension-abi")
