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
    set(VIBE_COMPILER_LAUNCHER "${VIBE_CCACHE_PROGRAM}")
    if(NOT CMAKE_HOST_WIN32)
      # Share cached objects between checkouts (git worktrees of parallel tasks): paths below the checkout are hashed
      # relative to the build directory, and the build directory itself is not hashed. Without this every new worktree
      # compiles everything from scratch. An object may then name another worktree in its debug info (gdb only).
      # One script instead of `cmake -E env ...`: JUCE's juceaide build cannot pass on a launcher with arguments.
      set(VIBE_COMPILER_LAUNCHER "${CMAKE_BINARY_DIR}/ccache-launcher.sh")
      file(WRITE "${VIBE_COMPILER_LAUNCHER}"
           "#!/bin/sh\nCCACHE_BASEDIR='${CMAKE_SOURCE_DIR}' CCACHE_NOHASHDIR=1 exec '${VIBE_CCACHE_PROGRAM}' \"$@\"\n")
      file(CHMOD "${VIBE_COMPILER_LAUNCHER}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
                                                         WORLD_READ WORLD_EXECUTE)
    endif()
    foreach(lang C CXX OBJC OBJCXX)
      if(NOT DEFINED CMAKE_${lang}_COMPILER_LAUNCHER)
        set(CMAKE_${lang}_COMPILER_LAUNCHER "${VIBE_COMPILER_LAUNCHER}")
      endif()
    endforeach()
  endif()
endif()

option(VIBE_BUILD_TESTS "Build the C++ unit tests (Catch2)" ON)
# T-051: the playback performance benchmark (tests/benchmark, CTest label "benchmark"). Off by default so the normal
# build and test suite do not grow; .github/workflows/benchmark.yml turns it on in a linux-release build.
option(VIBE_BUILD_BENCHMARKS "Build the playback performance benchmark (needs VIBE_BUILD_TESTS)" OFF)

# Desktop app (app/): JUCE window + WebView (WebView2 on Windows, WKWebView on macOS). On by default on
# Windows and macOS. On Linux it is opt-in because the JUCE WebView there needs the WebKitGTK and GTK 3
# development packages (libwebkit2gtk-4.1-dev, libgtk-3-dev), which the Linux CI job does not install.
# Turning it on also compiles JUCE's WebBrowserComponent into the engine library (JUCE_WEB_BROWSER=1).
if(WIN32 OR APPLE)
  set(_vibe_build_app_default ON)
else()
  set(_vibe_build_app_default OFF)
endif()
option(VIBE_BUILD_APP "Build the desktop app (app/)" ${_vibe_build_app_default})

# T-221: the kind of the desktop app. production is for users and has no DevTools; staging, for the PM's tests, opens
# them from the Help menu (Windows) and shows engine errors in their console. The default is the safe one; the presets
# for debug builds choose staging.
set(VIBE_CHANNEL "production" CACHE STRING "Kind of the desktop app: production or staging")
set_property(CACHE VIBE_CHANNEL PROPERTY STRINGS production staging)
if(NOT VIBE_CHANNEL MATCHES "^(production|staging)$")
  message(FATAL_ERROR "VIBE_CHANNEL must be production or staging, not '${VIBE_CHANNEL}'")
endif()

# Shared libraries we build (libmp3lame, third_party/lame) sit next to the executables in <build>/bin. Build RPATHs
# are relative ($ORIGIN) where the platform supports it, so a copied bin/ folder still finds them.
set(CMAKE_BUILD_RPATH_USE_ORIGIN ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Dependencies)

# Our sources are UTF-8 (without BOM). MSVC otherwise reads them in the system ANSI code page, which
# turns u8"..." literals with non-ASCII text into mojibake (and warns C4819 on non-ASCII comments).
# /utf-8 sets both the source and the execution character set to UTF-8. Added after
# include(Dependencies) so it applies to our directories (schema, engine, app, tests) and the JUCE /
# Tracktion module sources compiled into our targets, but not to the separately built third-party
# targets (Catch2, IXWebSocket). clang and GCC already default to UTF-8.
if(MSVC)
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)
endif()

enable_testing()

add_subdirectory(schema)
add_subdirectory(engine)
add_subdirectory(app)

if(VIBE_BUILD_TESTS)
  add_subdirectory(tests)
endif()
