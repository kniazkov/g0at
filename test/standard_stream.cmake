file(MAKE_DIRECTORY "${WORK}")
string(ASCII 26 ctrl_z)
file(WRITE "${WORK}/input" "A${ctrl_z}")
file(COPY "${SOURCE}" "${CHANNELS}" DESTINATION "${WORK}")
execute_process(COMMAND "${GOAT}" --compile standard.goat WORKING_DIRECTORY "${WORK}"
  COMMAND_ERROR_IS_FATAL ANY)
foreach(program standard.goat standard.gbin)
  execute_process(COMMAND "${GOAT}" "${program}" WORKING_DIRECTORY "${WORK}"
    INPUT_FILE "${WORK}/input" OUTPUT_FILE "${WORK}/output" ERROR_FILE "${WORK}/errors"
    RESULT_VARIABLE result TIMEOUT 20)
  file(READ "${WORK}/output" output HEX)
  file(READ "${WORK}/errors" errors HEX)
  if(NOT result STREQUAL "0" OR NOT output STREQUAL "000d0a1aff4344d096f09f988000" OR NOT errors STREQUAL "4245")
    file(READ "${WORK}/errors" diagnostic)
    message(FATAL_ERROR "Standard streams: exit ${result}, stdout ${output}, stderr ${errors}\n${diagnostic}")
  endif()
endforeach()

file(WRITE "${WORK}/pipe.goat" "if (stdin.canSeek || stdin.readAll() != #410d0a1a) throw \"pipe input\";")
file(WRITE "${WORK}/producer.goat" "if (stdout.canSeek) throw \"pipe output\"; stdout.write(#410d0a1a);")
execute_process(COMMAND "${GOAT}" producer.goat
  COMMAND "${GOAT}" pipe.goat WORKING_DIRECTORY "${WORK}"
  RESULTS_VARIABLE results TIMEOUT 20)
if(NOT results STREQUAL "0;0")
  message(FATAL_ERROR "Standard input pipe failed: ${results}")
endif()
