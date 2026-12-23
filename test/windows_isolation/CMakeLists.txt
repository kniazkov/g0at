# Copyright 2026 Ivan Kniazkov
# Distributed under the MIT license; see LICENSE.txt.
cmake_minimum_required(VERSION 3.13)
project(goat_windows_isolation C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
include(CTest)
if(NOT WIN32)
  return()
endif()

set(layout "${CMAKE_CURRENT_BINARY_DIR}/DLL experiment")
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(manifest_arch amd64)
else()
  set(manifest_arch x86)
endif()
foreach(mark IN ITEMS 1 2)
  foreach(role IN ITEMS ink badge journal late)
    set(t "windows_isolation_${role}_${mark}")
    add_library("${t}" SHARED fixture.c)
    target_compile_definitions("${t}" PRIVATE "ROLE_${role}=1" "MARK=${mark}")
    set_target_properties("${t}" PROPERTIES PREFIX "" OUTPUT_NAME "${role}"
      RUNTIME_OUTPUT_DIRECTORY "${layout}/plain-${mark}"
      ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/imports/${mark}")
  endforeach()
  target_link_libraries(windows_isolation_badge_${mark} PRIVATE windows_isolation_ink_${mark})
  target_link_libraries(windows_isolation_journal_${mark} PRIVATE windows_isolation_badge_${mark})
endforeach()

add_executable(windows_dll_isolation experiment.c)
target_compile_definitions(windows_dll_isolation PRIVATE _WIN32_WINNT=0x0602 UNICODE _UNICODE)
if(MINGW)
  target_link_options(windows_dll_isolation PRIVATE -municode)
endif()

# Prepared layouts copy vendor bytes without relinking or adding PE resources.
set(layout_stamp "${CMAKE_CURRENT_BINARY_DIR}/windows-dll-isolation.stamp")
set(fixture_dependencies "")
foreach(mark IN ITEMS 1 2)
  foreach(role IN ITEMS ink badge journal late)
    list(APPEND fixture_dependencies windows_isolation_${role}_${mark})
  endforeach()
endforeach()
add_custom_command(OUTPUT "${layout_stamp}"
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${layout}"
    "-DPLAIN1=$<TARGET_FILE_DIR:windows_isolation_journal_1>"
    "-DPLAIN2=$<TARGET_FILE_DIR:windows_isolation_journal_2>"
    "-DARCH=${manifest_arch}"
    "-DSTAMP=${layout_stamp}" -P "${CMAKE_CURRENT_SOURCE_DIR}/prepare.cmake"
  DEPENDS ${fixture_dependencies} "${CMAKE_CURRENT_SOURCE_DIR}/prepare.cmake"
  VERBATIM)
add_custom_target(windows_dll_isolation_layout DEPENDS "${layout_stamp}")
add_dependencies(windows_dll_isolation windows_dll_isolation_layout)

foreach(mode IN ITEMS plain-ab plain-ba side-ab side-ba identical nested threads missing reload direct)
  add_test(NAME "native.windows_isolation.${mode}" COMMAND windows_dll_isolation
    "${mode}" "${layout}" "$<TARGET_FILE_DIR:windows_isolation_journal_1>"
    "$<TARGET_FILE_DIR:windows_isolation_journal_2>")
  set_tests_properties("native.windows_isolation.${mode}" PROPERTIES
    LABELS "windows-dll-isolation" TIMEOUT 45)
endforeach()
