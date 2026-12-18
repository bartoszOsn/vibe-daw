# Third-party dependencies, pinned to exact commits and added with CPM.
#
# Set CPM_SOURCE_CACHE (environment or cache variable), e.g. ~/.cache/CPM, to share downloads
# between build directories and worktrees.
#
# Every dependency is fetched with vibe_fetch_git_commit(): a shallow (depth 1) fetch of exactly the
# pinned commit SHA, retried on failure and verified with `git rev-parse HEAD`. Full clones of JUCE
# and Tracktion Engine are large and failed transiently on CI runners. CPM/FetchContent's own
# GIT_SHALLOW is not used: JUCE is pinned to a commit that is not a tag, and CMake shallow-clones
# with --no-single-branch, which still downloads every branch tip and tagged commit.

include(CPM)
find_package(Git REQUIRED)

# Fails the configure step unless the git checkout in <source_dir> is at <commit>. Sources without
# git metadata are accepted: the CI CPM cache strips .git and is keyed on the hash of this file.
function(vibe_verify_git_commit name source_dir commit)
  if(NOT EXISTS "${source_dir}/.git")
    message(STATUS "${name}: no git metadata in ${source_dir}, commit not verified (cached sources)")
    return()
  endif()
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
    WORKING_DIRECTORY "${source_dir}"
    OUTPUT_VARIABLE _head
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _result)
  if(NOT _result EQUAL 0 OR NOT _head STREQUAL commit)
    message(FATAL_ERROR "${name}: ${source_dir} is at '${_head}', expected pinned commit ${commit}. "
                        "Delete that directory and configure again.")
  endif()
endfunction()

# Shallow-fetches <repository> at exactly <commit> (git fetch --depth 1 <repository> <commit>, retried)
# into the CPM source cache (or the build tree without one) and returns the directory in <out_var>.
# No submodules are fetched. A finished checkout is marked with .vibe-commit and reused.
function(vibe_fetch_git_commit name repository commit out_var)
  string(TOLOWER "${name}" _lower)
  string(SUBSTRING "${commit}" 0 12 _short)
  if(CPM_SOURCE_CACHE)
    set(_dir "${CPM_SOURCE_CACHE}/${_lower}/git-${_short}")
  else()
    set(_dir "${CMAKE_BINARY_DIR}/_deps/${_lower}-src")
  endif()
  set(${out_var} "${_dir}" PARENT_SCOPE)

  get_filename_component(_parent "${_dir}" DIRECTORY)
  file(MAKE_DIRECTORY "${_parent}")
  file(LOCK "${_dir}.lock" GUARD FUNCTION)

  if(EXISTS "${_dir}/.vibe-commit")
    file(READ "${_dir}/.vibe-commit" _marker)
    string(STRIP "${_marker}" _marker)
    if(_marker STREQUAL commit)
      vibe_verify_git_commit(${name} "${_dir}" ${commit})
      return()
    endif()
  endif()

  message(STATUS "${name}: fetching ${repository} at ${commit} (depth 1)")
  file(REMOVE_RECURSE "${_dir}")
  file(MAKE_DIRECTORY "${_dir}")
  execute_process(COMMAND "${GIT_EXECUTABLE}" -c init.defaultBranch=main init -q
                  WORKING_DIRECTORY "${_dir}" COMMAND_ERROR_IS_FATAL ANY)
  foreach(_attempt RANGE 1 3)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" fetch -q --depth 1 --no-tags "${repository}" ${commit}
      WORKING_DIRECTORY "${_dir}"
      RESULT_VARIABLE _result)
    if(_result EQUAL 0)
      break()
    endif()
    message(STATUS "${name}: git fetch attempt ${_attempt} failed (${_result})")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 10)
  endforeach()
  if(NOT _result EQUAL 0)
    message(FATAL_ERROR "${name}: could not fetch ${repository} at ${commit}")
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -c advice.detachedHead=false checkout -q --detach FETCH_HEAD
                  WORKING_DIRECTORY "${_dir}" COMMAND_ERROR_IS_FATAL ANY)
  vibe_verify_git_commit(${name} "${_dir}" ${commit})
  file(WRITE "${_dir}/.vibe-commit" "${commit}\n")
endfunction()

# Tracktion Engine (GPLv3 / commercial). Pinned to tag v3.2.0 (VIBE_TRACKTION_COMMIT is the commit
# the tag points to).
# Its JUCE git submodule (modules/juce) uses an SSH URL (git@github.com:...), which fails on machines
# without GitHub SSH keys (CI). vibe_fetch_git_commit() never fetches submodules, and JUCE is added
# separately at exactly the commit the submodule points to in this release.
# VIBE_TRACKTION_VERSION and VIBE_TRACKTION_COMMIT must always be changed together (the version
# string is printed by `vibe-engine --version`); also update VIBE_JUCE_COMMIT to the new
# modules/juce submodule commit.
set(VIBE_TRACKTION_VERSION "3.2.0")
set(VIBE_TRACKTION_COMMIT "0a5f4e6a5f53d09c89b414a44386a12df7fa1ec6")

# JUCE 8 (AGPLv3 / commercial; GPLv3-compatible use) at the commit referenced by
# tracktion_engine v3.2.0 (modules/juce submodule).
set(VIBE_JUCE_COMMIT "19edd538429c93d277bf95b55aaa7e3eb545f951")

# This commit is 8.0.6-19-g19edd53842, not a release tag.
vibe_fetch_git_commit(JUCE https://github.com/juce-framework/JUCE.git ${VIBE_JUCE_COMMIT} _vibe_juce_dir)
CPMAddPackage(
  NAME JUCE
  SOURCE_DIR "${_vibe_juce_dir}"
  EXCLUDE_FROM_ALL YES
  OPTIONS "JUCE_BUILD_EXAMPLES OFF" "JUCE_BUILD_EXTRAS OFF" "JUCE_ENABLE_MODULE_SOURCE_GROUPS ON")

# JUCE's recommended config flags hard-code /Zi for MSVC Debug; use /Z7 like the rest of the build
# (see CMAKE_MSVC_DEBUG_INFORMATION_FORMAT in the top-level CMakeLists.txt) so ccache can cache it.
if(MSVC)
  get_target_property(_vibe_juce_config_flags juce_recommended_config_flags INTERFACE_COMPILE_OPTIONS)
  string(REPLACE "/Zi" "/Z7" _vibe_juce_config_flags "${_vibe_juce_config_flags}")
  set_target_properties(juce_recommended_config_flags PROPERTIES INTERFACE_COMPILE_OPTIONS
                                                                 "${_vibe_juce_config_flags}")
  unset(_vibe_juce_config_flags)
endif()

vibe_fetch_git_commit(tracktion_engine https://github.com/Tracktion/tracktion_engine.git
                      ${VIBE_TRACKTION_COMMIT} tracktion_engine_SOURCE_DIR)

# Register tracktion_core, tracktion_graph and tracktion_engine as JUCE modules
# (targets tracktion::tracktion_*).
add_subdirectory("${tracktion_engine_SOURCE_DIR}/modules" "${CMAKE_BINARY_DIR}/_deps/tracktion_modules"
                 EXCLUDE_FROM_ALL)

# Catch2 v3 (BSL-1.0, GPLv3-compatible) for C++ unit tests. Pinned to tag v3.9.1 = commit below.
if(VIBE_BUILD_TESTS)
  set(VIBE_CATCH2_COMMIT "644821ce28cb25d7992a4d0375b1d83214392592") # v3.9.1
  vibe_fetch_git_commit(Catch2 https://github.com/catchorg/Catch2.git ${VIBE_CATCH2_COMMIT} _vibe_catch2_dir)
  CPMAddPackage(
    NAME Catch2
    VERSION 3.9.1
    SOURCE_DIR "${_vibe_catch2_dir}"
    EXCLUDE_FROM_ALL YES
    OPTIONS "CATCH_INSTALL_DOCS OFF" "CATCH_INSTALL_EXTRAS OFF")
  list(APPEND CMAKE_MODULE_PATH "${Catch2_SOURCE_DIR}/extras")
endif()

# nlohmann/json (MIT, GPLv3-compatible) for the generated command (de)serializers (vibe_schema).
# Pinned to tag v3.12.0 = commit below. Header-only.
set(VIBE_NLOHMANN_JSON_COMMIT "55f93686c01528224f448c19128836e7df245f72") # v3.12.0
vibe_fetch_git_commit(nlohmann_json https://github.com/nlohmann/json.git ${VIBE_NLOHMANN_JSON_COMMIT}
                      _vibe_nlohmann_json_dir)
CPMAddPackage(
  NAME nlohmann_json
  VERSION 3.12.0
  SOURCE_DIR "${_vibe_nlohmann_json_dir}"
  EXCLUDE_FROM_ALL YES
  OPTIONS "JSON_BuildTests OFF" "JSON_Install OFF")

# IXWebSocket (BSD-3-Clause, GPLv3-compatible) for the engine's localhost WebSocket JSON-RPC server
# (engine/rpc). Pinned to tag v11.4.6 (commit below). Built without TLS and without zlib
# (no permessage-deflate): the server only listens on 127.0.0.1, so neither is needed and the
# build has no extra system dependencies on Windows/macOS/Linux.
set(VIBE_IXWEBSOCKET_COMMIT "2efe037c9cc96fd536774f17bdb5215161ee5087") # v11.4.6
vibe_fetch_git_commit(ixwebsocket https://github.com/machinezone/IXWebSocket.git ${VIBE_IXWEBSOCKET_COMMIT}
                      _vibe_ixwebsocket_dir)
CPMAddPackage(
  NAME ixwebsocket
  VERSION 11.4.6
  SOURCE_DIR "${_vibe_ixwebsocket_dir}"
  EXCLUDE_FROM_ALL YES
  OPTIONS "USE_TLS OFF" "USE_ZLIB OFF" "USE_WS OFF" "USE_TEST OFF" "BUILD_DEMO OFF"
          "IXWEBSOCKET_INSTALL OFF" "BUILD_SHARED_LIBS OFF")
if(TARGET ixwebsocket)
  set_target_properties(ixwebsocket PROPERTIES POSITION_INDEPENDENT_CODE ON)
  # Third-party code: its warnings (e.g. unused parameters in the zlib-less stubs) are not ours to fix.
  if(MSVC)
    target_compile_options(ixwebsocket PRIVATE /W0)
  else()
    target_compile_options(ixwebsocket PRIVATE -w)
  endif()
endif()
