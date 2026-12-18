# Third-party dependencies, pinned to exact commits and fetched with CPM.
#
# Set CPM_SOURCE_CACHE (environment or cache variable), e.g. ~/.cache/CPM, to share downloads
# between build directories and worktrees.

include(CPM)

# Tracktion Engine (GPLv3 / commercial). Pinned to tag v3.2.0.
# Its JUCE git submodule (modules/juce) uses an SSH URL (git@github.com:...), which fails on machines
# without GitHub SSH keys (CI). The submodule is therefore disabled with
# GIT_CONFIG submodule.modules/juce.update=none below, and JUCE is added separately at exactly the
# commit the submodule points to in this release.
# Note: `GIT_SUBMODULES ""` does NOT work here: CPM forwards arguments unquoted, the empty value is
# dropped and FetchContent falls back to cloning all submodules recursively.
# VIBE_TRACKTION_VERSION and VIBE_TRACKTION_COMMIT must always be changed together (the version
# string is printed by `vibe-engine --version`); also update VIBE_JUCE_COMMIT to the new
# modules/juce submodule commit.
set(VIBE_TRACKTION_VERSION "3.2.0")
set(VIBE_TRACKTION_COMMIT "0a5f4e6a5f53d09c89b414a44386a12df7fa1ec6")

# JUCE 8 (AGPLv3 / commercial; GPLv3-compatible use) at the commit referenced by
# tracktion_engine v3.2.0 (modules/juce submodule).
set(VIBE_JUCE_COMMIT "19edd538429c93d277bf95b55aaa7e3eb545f951")

CPMAddPackage(
  NAME JUCE
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG ${VIBE_JUCE_COMMIT}
  GIT_SHALLOW OFF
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

CPMAddPackage(
  NAME tracktion_engine
  GIT_REPOSITORY https://github.com/Tracktion/tracktion_engine.git
  GIT_TAG ${VIBE_TRACKTION_COMMIT}
  GIT_SHALLOW OFF
  GIT_CONFIG "submodule.modules/juce.update=none"
  DOWNLOAD_ONLY YES)

if(NOT tracktion_engine_SOURCE_DIR)
  message(FATAL_ERROR "tracktion_engine was not fetched")
endif()

# Register tracktion_core, tracktion_graph and tracktion_engine as JUCE modules
# (targets tracktion::tracktion_*).
add_subdirectory("${tracktion_engine_SOURCE_DIR}/modules" "${CMAKE_BINARY_DIR}/_deps/tracktion_modules"
                 EXCLUDE_FROM_ALL)

# Catch2 v3 (BSL-1.0, GPLv3-compatible) for C++ unit tests. Pinned to tag v3.9.1 (commit below).
if(VIBE_BUILD_TESTS)
  set(VIBE_CATCH2_COMMIT "644821ce28cb25d7992a4d0375b1d83214392592") # v3.9.1
  CPMAddPackage(
    NAME Catch2
    VERSION 3.9.1
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG ${VIBE_CATCH2_COMMIT}
    EXCLUDE_FROM_ALL YES
    OPTIONS "CATCH_INSTALL_DOCS OFF" "CATCH_INSTALL_EXTRAS OFF")
  list(APPEND CMAKE_MODULE_PATH "${Catch2_SOURCE_DIR}/extras")
endif()

# nlohmann/json (MIT, GPLv3-compatible) for the generated command (de)serializers (vibe_schema).
# Pinned to tag v3.12.0 (commit below). Header-only.
set(VIBE_NLOHMANN_JSON_COMMIT "55f93686c01528224f448c19128836e7df245f72") # v3.12.0
CPMAddPackage(
  NAME nlohmann_json
  VERSION 3.12.0
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG ${VIBE_NLOHMANN_JSON_COMMIT}
  EXCLUDE_FROM_ALL YES
  OPTIONS "JSON_BuildTests OFF" "JSON_Install OFF")
