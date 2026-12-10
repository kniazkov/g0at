file(MAKE_DIRECTORY "${WORK}")
string(ASCII 26 ctrl_z)
file(WRITE "${WORK}/input" "A${ctrl_z}")
file(COPY "${CMAKE_CURRENT_LIST_DIR}/data/streams/input.goat" "${SOURCE}" "${CHANNELS}" DESTINATION "${WORK}")
execute_process(COMMAND "${GOAT}" --compile standard.goat WORKING_DIRECTORY "${WORK}"
  COMMAND_ERROR_IS_FATAL ANY)
set(eol "0a")
if(WIN32)
  set(eol "0d0a")
endif()
set(prefix "000d0a1aff4344d096f09f9880003432${eol}${eol}")
foreach(program standard.goat standard.gbin)
  execute_process(COMMAND "${GOAT}" "${program}" WORKING_DIRECTORY "${WORK}"
    INPUT_FILE "${WORK}/input" OUTPUT_FILE "${WORK}/output" ERROR_FILE "${WORK}/errors"
    RESULT_VARIABLE result TIMEOUT 20)
  file(READ "${WORK}/output" output HEX)
  file(READ "${WORK}/errors" errors HEX)
  string(REGEX MATCHALL "414141${eol}" first "${output}")
  string(REGEX MATCHALL "424242${eol}" second "${output}")
  list(LENGTH first a)
  list(LENGTH second b)
  if(NOT result STREQUAL "0" OR NOT errors STREQUAL "4245" OR NOT a EQUAL 50 OR NOT b EQUAL 50
     OR NOT output MATCHES "^${prefix}((414141|424242)${eol})+d096f09f988000$")
    file(READ "${WORK}/errors" diagnostic)
    message(FATAL_ERROR "Standard streams: exit ${result}, stdout ${output}, stderr ${errors}\n${diagnostic}")
  endif()
endforeach()

file(WRITE "${WORK}/pipe.goat" "if (stdin.canSeek || input() != \"one\" || stdin.readAll() != #74776f0a410d0a1a) throw \"pipe input\";")
file(WRITE "${WORK}/producer.goat" "if (stdout.canSeek) throw \"pipe output\"; stdout.write(#6f6e650a74776f0a410d0a1a);")
execute_process(COMMAND "${GOAT}" producer.goat
  COMMAND "${GOAT}" pipe.goat WORKING_DIRECTORY "${WORK}"
  RESULTS_VARIABLE results TIMEOUT 20)
if(NOT results STREQUAL "0;0")
  message(FATAL_ERROR "Standard input pipe failed: ${results}")
endif()

# Write exact bytes on both platforms, with CR at the end of a 4096-byte buffer.
file(WRITE "${WORK}/lines.goat" [=[
print("x".repeat(4095));
print("\r\none\ntwo\nA\r\nB\rC\r\n\nD\r\nE\nleft\nright\n");
print("\r\nПривет 😀\n");
stdout.write(#ff0a000a);
print("x".repeat(10000));
]=])
execute_process(COMMAND "${GOAT}" lines.goat WORKING_DIRECTORY "${WORK}"
  OUTPUT_FILE "${WORK}/lines" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${GOAT}" --compile input.goat WORKING_DIRECTORY "${WORK}"
  COMMAND_ERROR_IS_FATAL ANY)
foreach(program input.goat input.gbin)
  execute_process(COMMAND "${GOAT}" "${program}" WORKING_DIRECTORY "${WORK}"
    INPUT_FILE "${WORK}/lines" TIMEOUT 10 COMMAND_ERROR_IS_FATAL ANY)
endforeach()
