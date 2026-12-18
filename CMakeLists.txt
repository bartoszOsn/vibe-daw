cmake_minimum_required(VERSION 3.25)

# The project version is the single source of the Vibe DAW version (semantic versioning).
project(VibeDAW VERSION 0.1.0 LANGUAGES C CXX)

if(APPLE)
  enable_language(OBJC OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  # Debug info embedded in the object files (/Z7) instead of a shared PDB (/Zi): compiler caches
  # (ccache, used by CI) can only cache /Z7 compilations, and parallel Ninja builds need no /FS.
  # The linker still writes a PDB. JUCE's /Zi is rewritten to match in cmake/Dependencies.cmake.
  set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
endif()

if(APPLE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
endif()

# Use ccache when available.
option(VIBE_USE_CCACHE "Use ccache as compiler launcher when found" ON)
if(VIBE_USE_CCACHE)
  find_program(VIBE_CCACHE_PROGRAM ccache)
  if(VIBE_CCACHE_PROGRAM)
    message(STATUS "Using ccache: ${VIBE_CCACHE_PROGRAM}")
    foreach(lang C CXX OBJC OBJCXX)
      if(NOT DEFINED CMAKE_${lang}_COMPILER_LAUNCHER)
        set(CMAKE_${lang}_COMPILER_LAUNCHER "${VIBE_CCACHE_PROGRAM}")
      endif()
    endforeach()
  endif()
endif()

option(VIBE_BUILD_TESTS "Build the C++ unit tests (Catch2)" ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Dependencies)

enable_testing()

add_subdirectory(schema)
add_subdirectory(engine)

if(VIBE_BUILD_TESTS)
  add_subdirectory(tests)
endif()
