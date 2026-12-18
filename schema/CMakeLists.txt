# vibe_schema: C++ types generated from the command schema (schema/commands/*.json,
# schema/notifications/*.json, schema/types/*.json).
#
# The generator (schema/codegen/generate.py, Python 3 standard library only) runs at build time whenever
# a schema file or the generator changes. The CONFIGURE_DEPENDS globs make CMake re-run (at the start of
# the next build) when a schema file is added or removed, so a new command needs no manual steps.
# The same run also writes the TypeScript types to VIBE_SCHEMA_TS_OUT (package @vibe-daw/schema).

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

set(VIBE_SCHEMA_TS_OUT "${CMAKE_CURRENT_SOURCE_DIR}/ts/generated"
    CACHE PATH "Output directory of the generated TypeScript command types")

file(GLOB VIBE_SCHEMA_COMMAND_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/commands/*.json")
file(GLOB VIBE_SCHEMA_NOTIFICATION_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/notifications/*.json")
file(GLOB VIBE_SCHEMA_TYPE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/types/*.json")
list(SORT VIBE_SCHEMA_COMMAND_FILES)
list(SORT VIBE_SCHEMA_NOTIFICATION_FILES)

set(VIBE_SCHEMA_GENERATOR "${CMAKE_CURRENT_SOURCE_DIR}/codegen/generate.py")
set(VIBE_SCHEMA_CPP_OUT "${CMAKE_CURRENT_BINARY_DIR}/generated")

# The input list is rewritten only when its content changes, so removing a schema file (which shrinks
# DEPENDS but does not touch any remaining input) still triggers regeneration.
list(JOIN VIBE_SCHEMA_COMMAND_FILES "\n" VIBE_SCHEMA_INPUT_LIST_CONTENT)
if(VIBE_SCHEMA_NOTIFICATION_FILES)
  list(JOIN VIBE_SCHEMA_NOTIFICATION_FILES "\n" VIBE_SCHEMA_NOTIFICATION_LIST_CONTENT)
  string(APPEND VIBE_SCHEMA_INPUT_LIST_CONTENT "\n${VIBE_SCHEMA_NOTIFICATION_LIST_CONTENT}")
endif()
set(VIBE_SCHEMA_INPUT_LIST "${CMAKE_CURRENT_BINARY_DIR}/schema_commands.txt")
file(CONFIGURE OUTPUT "${VIBE_SCHEMA_INPUT_LIST}" CONTENT "${VIBE_SCHEMA_INPUT_LIST_CONTENT}\n")

set(VIBE_SCHEMA_OUTPUTS
    "${VIBE_SCHEMA_CPP_OUT}/include/vibe/schema/Commands.h"
    "${VIBE_SCHEMA_CPP_OUT}/include/vibe/schema/Samples.h"
    "${VIBE_SCHEMA_CPP_OUT}/src/Commands.cpp"
    "${VIBE_SCHEMA_TS_OUT}/commands.ts")
set(VIBE_SCHEMA_STAMP "${CMAKE_CURRENT_BINARY_DIR}/schema_codegen.stamp")

# The generator rewrites an output only when its content changes (atomically, via a temporary file), so
# an unchanged output keeps its timestamp and nothing that depends on it is rebuilt (Ninja restats custom
# command outputs). The stamp is written on every successful run.
add_custom_command(
  OUTPUT "${VIBE_SCHEMA_STAMP}" ${VIBE_SCHEMA_OUTPUTS}
  COMMAND "${Python3_EXECUTABLE}" "${VIBE_SCHEMA_GENERATOR}" --schema-dir "${CMAKE_CURRENT_SOURCE_DIR}"
          --input-list "${VIBE_SCHEMA_INPUT_LIST}" --cpp-out "${VIBE_SCHEMA_CPP_OUT}" --ts-out
          "${VIBE_SCHEMA_TS_OUT}" --stamp "${VIBE_SCHEMA_STAMP}"
  DEPENDS "${VIBE_SCHEMA_GENERATOR}" "${VIBE_SCHEMA_INPUT_LIST}" ${VIBE_SCHEMA_COMMAND_FILES}
          ${VIBE_SCHEMA_NOTIFICATION_FILES}
          ${VIBE_SCHEMA_TYPE_FILES}
  COMMENT "Generating C++ and TypeScript command types from schema/"
  VERBATIM)

add_custom_target(vibe_schema_codegen DEPENDS "${VIBE_SCHEMA_STAMP}")

add_library(vibe_schema STATIC "${VIBE_SCHEMA_CPP_OUT}/src/Commands.cpp")
add_library(vibe::schema ALIAS vibe_schema)
add_dependencies(vibe_schema vibe_schema_codegen)
target_include_directories(vibe_schema PUBLIC "${VIBE_SCHEMA_CPP_OUT}/include")
target_link_libraries(vibe_schema PUBLIC nlohmann_json::nlohmann_json)
target_compile_features(vibe_schema PUBLIC cxx_std_20)
set_target_properties(vibe_schema PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
  target_compile_options(vibe_schema PRIVATE /W4)
else()
  target_compile_options(vibe_schema PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

# Generator unit tests (Python unittest).
if(VIBE_BUILD_TESTS)
  add_test(NAME "T-004 codegen generator unit tests"
           COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/codegen" -p
                   "test_*.py" -v)
  # Lets the generator tests compile generated code for synthetic schemas (GCC/Clang command line only).
  if(NOT MSVC)
    set_tests_properties(
      "T-004 codegen generator unit tests"
      PROPERTIES
        ENVIRONMENT
        "VIBE_CODEGEN_CXX=${CMAKE_CXX_COMPILER};VIBE_CODEGEN_INCLUDES=$<JOIN:$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>,|>"
    )
  endif()
endif()
