# Cleanup errors are silent on both standard streams, including in Release builds.
execute_process(COMMAND "${PROGRAM}" "${MODE}"
  RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 25)
if(NOT result STREQUAL "0" OR NOT output STREQUAL "" OR NOT error STREQUAL "")
  message(FATAL_ERROR "Cleanup ${MODE}: ${result}\nstdout: ${output}\nstderr: ${error}")
endif()
