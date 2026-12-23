# Copyright 2026 Ivan Kniazkov. Descriptor-only prototype for #1131.
cmake_minimum_required(VERSION 3.18)
project(journal_descriptor C)
set(GOAT_INCLUDE_DIR "" CACHE PATH "Public Goat SDK include directory")
set(GOAT_EXTENSION_PROFILE "" CACHE STRING "Concrete Goat target profile matching the compiler")
set(GOAT_EXTENSION_MIN_API_REVISION 1 CACHE STRING "Minimum required service revision")
if(NOT EXISTS "${GOAT_INCLUDE_DIR}/goat/extension.h" OR GOAT_EXTENSION_PROFILE STREQUAL "")
  message(FATAL_ERROR "Specify GOAT_INCLUDE_DIR and GOAT_EXTENSION_PROFILE")
endif()
add_library(journal SHARED native/entry.c)
target_include_directories(journal PRIVATE "${GOAT_INCLUDE_DIR}")
target_compile_features(journal PRIVATE c_std_11)
target_compile_definitions(journal PRIVATE GOAT_EXTENSION_MIN_API_REVISION=${GOAT_EXTENSION_MIN_API_REVISION})
set_target_properties(journal PROPERTIES OUTPUT_NAME goat_journal
  PREFIX "${CMAKE_SHARED_LIBRARY_PREFIX}" SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}"
  LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>"
  RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/bin>")
set(JOURNAL_LIBRARY "bin/${CMAKE_SHARED_LIBRARY_PREFIX}goat_journal${CMAKE_SHARED_LIBRARY_SUFFIX}")
configure_file(journal.gmod.in journal.gmod @ONLY)
configure_file(journal.goat journal.goat COPYONLY)
