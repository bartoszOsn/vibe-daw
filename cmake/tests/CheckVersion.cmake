# Runs `${EXE} --version` and checks that it exits 0 and prints "vibe-engine <semver>"
# matching EXPECTED_VERSION (the top-level project version).
execute_process(
  COMMAND "${EXE}" --version
  RESULT_VARIABLE result
  OUTPUT_VARIABLE output
  ERROR_VARIABLE error)

if(NOT result EQUAL 0)
  message(FATAL_ERROR "`${EXE} --version` exited with ${result}\nstdout: ${output}\nstderr: ${error}")
endif()

set(semver_regex
    "^vibe-engine (0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)(-[0-9A-Za-z.-]+)?(\\+[0-9A-Za-z.-]+)?\n")
if(NOT output MATCHES "${semver_regex}")
  message(FATAL_ERROR "Output is not 'vibe-engine <semver>': '${output}'")
endif()

if(NOT output MATCHES "^vibe-engine ${EXPECTED_VERSION}[\n +-]")
  message(FATAL_ERROR "Expected version ${EXPECTED_VERSION}, got: '${output}'")
endif()

message(STATUS "OK: ${output}")
