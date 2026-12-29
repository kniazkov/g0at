# Copyright 2026 Ivan Kniazkov
# Distributed under the MIT license. See LICENSE.txt.
cmake_minimum_required(VERSION 3.13)

set(number "(0|[1-9][0-9]*)")
string(LENGTH "goat ${EXPECTED}\r\n" longest)
if(NOT EXPECTED MATCHES "^${number}[.]${number}[.]${number}$" OR EXPECTED STREQUAL "0.0.0"
    OR longest GREATER 128)
  message(FATAL_ERROR "Invalid interpreter version '${EXPECTED}'")
endif()

file(MAKE_DIRECTORY "${WORK}/empty")
file(WRITE "${WORK}/stdin" "")
file(WRITE "${WORK}/expected" "goat ${EXPECTED}")
file(READ "${WORK}/expected" prefix HEX)
foreach(language en ru)
  set(ENV{GOAT_LANGUAGE} "${language}")
  set(log "${WORK}/${language}")
  execute_process(COMMAND "${GOAT}" --version WORKING_DIRECTORY "${WORK}/empty"
    INPUT_FILE "${WORK}/stdin" OUTPUT_FILE "${log}.stdout" ERROR_FILE "${log}.stderr"
    RESULT_VARIABLE status TIMEOUT 5)
  file(READ "${log}.stdout" bytes HEX)
  file(READ "${log}.stderr" errors HEX)
  if(NOT status STREQUAL "0" OR NOT errors STREQUAL ""
      OR NOT bytes MATCHES "^${prefix}(0d)?0a$")
    message(FATAL_ERROR "GOAT_LANGUAGE=${language} returned ${status}. See ${log}.stdout and ${log}.stderr")
  endif()
  execute_process(COMMAND "${GOAT}" --help WORKING_DIRECTORY "${WORK}/empty"
    OUTPUT_VARIABLE help TIMEOUT 5)
  if(NOT help MATCHES "--version")
    message(FATAL_ERROR "Missing --version in ${language} help")
  endif()
endforeach()

# The script always writes a marker if reached. Compilation must not create an archive either.
file(WRITE "${WORK}/example.goat" "print(\"ran\"); for (const arg in Process.current().arguments) print(arg);")
file(REMOVE "${WORK}/example.gbin")
function(reject)
  execute_process(COMMAND "${GOAT}" ${ARGV} WORKING_DIRECTORY "${WORK}" INPUT_FILE "${WORK}/stdin"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 5)
  if(NOT status STREQUAL "1" OR NOT output STREQUAL "" OR NOT error MATCHES "--version"
      OR EXISTS "${WORK}/example.gbin")
    message(FATAL_ERROR "${ARGV} returned ${status}, stdout '${output}', stderr '${error}'")
  endif()
endfunction()
reject(--version example.goat)
reject(example.goat --version)
reject(--compile example.goat --version)
reject(--version --version)

execute_process(COMMAND "${GOAT}" example.goat -- --version WORKING_DIRECTORY "${WORK}"
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 5)
if(NOT status STREQUAL "0" OR NOT output STREQUAL "ran--version" OR NOT error STREQUAL "")
  message(FATAL_ERROR "Literal argument returned ${status}, stdout '${output}', stderr '${error}'")
endif()
