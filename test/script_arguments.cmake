# Copyright 2026 Ivan Kniazkov
# Exercise the real launcher, including the boundary between Goat and script options.
file(MAKE_DIRECTORY "${WORK}")
file(COPY "${SOURCE}" DESTINATION "${WORK}")
function(run_checked expected)
  execute_process(COMMAND "${GOAT}" ${ARGN} WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 20)
  if(NOT status EQUAL 0 OR NOT output STREQUAL expected)
    message(FATAL_ERROR "${ARGN} returned ${status}, stdout '${output}', stderr '${error}'")
  endif()
endfunction()

# The empty argument must go directly into execute_process, not through a CMake list.
function(check_arguments)
  execute_process(COMMAND "${GOAT}" ${ARGV} first --native off -- --native "two words" "" "🥐 Привет" --
    WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 20)
  if(NOT status EQUAL 0 OR NOT out STREQUAL "ok")
    message(FATAL_ERROR "${ARGV} returned ${status}, stdout '${out}', stderr '${err}'")
  endif()
endfunction()

run_checked("" --compile main.goat -- ignore-at-build)
foreach(input main.goat main.gbin)
  run_checked(empty "${input}")
  check_arguments("${input}")
endforeach()
check_arguments(--optimize none main.goat)

file(WRITE "${WORK}/lib.goat" "external proc = Process.current();")
file(WRITE "${WORK}/lib.gmod" [=[
{"formatVersion":1,"name":"lib","version":"1","main":"lib.goat"}
]=])
file(WRITE "${WORK}/app.goat" [=[
const lib = import "lib";
const proc = Process.current();
if (lib.proc != proc || lib.proc.arguments != proc.arguments) throw "module process";
if (proc.arguments.length != 1) throw "module argument count";
print(proc.arguments[0]);
]=])
file(WRITE "${WORK}/app.gmod" [=[
{"formatVersion":1,"name":"app","version":"1","main":"app.goat","dependencies":{"lib":"1"}}
]=])
run_checked("" build lib.gmod --native off)
run_checked("" build app.gmod --native off -- old)
run_checked(one run app.gmod --native off -- one)
run_checked(two run modules/app/1.gbin --module-dir modules --native off -- two)
