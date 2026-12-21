# libmp3lame (LAME 3.100, LGPL-2.0-or-later) as a separate shared library (T-092, docs/THIRD_PARTY.md).
#
# Input (cmake/Dependencies.cmake): lame_SOURCE_DIR (the pinned, SHA-256-verified source tarball),
# VIBE_LAME_VERSION, VIBE_LAME_URL, VIBE_LAME_SHA256.
#
# Output: target vibe_mp3lame (alias vibe::mp3lame), a SHARED library
#   Linux   <build>/bin/libmp3lame.so.0      (SONAME libmp3lame.so.0, like upstream's libtool build)
#   macOS   <build>/bin/libmp3lame.0.dylib   (install name @rpath/libmp3lame.0.dylib)
#   Windows <build>/bin/libmp3lame.dll       (+ import library libmp3lame.lib; upstream's MSVC name)
# next to vibe-engine and vibe-tests, so they find it (Windows: DLL search in the exe folder; Linux: build RPATH
# $ORIGIN, CMAKE_BUILD_RPATH_USE_ORIGIN in the top-level CMakeLists.txt; macOS: CMake's build RPATH). Only the
# library's public API (include/libmp3lame.sym minus what this build does not compile) is exported.
#
# The licence texts and a pointer to the exact source are copied next to it into <bin>/licenses/ after every
# build of the library (LGPL-2.0 section 6 / 4: the source offer travels with the binary).
#
# What is built: the portable C encoder from libmp3lame/ only. Not built: the lame frontend, the mpglib
# decoder (HAVE_MPGLIB, hip_* / lame_decode* API), the NASM and SSE routines, the ACM/DirectShow wrappers.

set(_src "${lame_SOURCE_DIR}")

add_library(vibe_mp3lame SHARED)
add_library(vibe::mp3lame ALIAS vibe_mp3lame)

target_sources(
  vibe_mp3lame
  PRIVATE "${_src}/libmp3lame/VbrTag.c"
          "${_src}/libmp3lame/bitstream.c"
          "${_src}/libmp3lame/encoder.c"
          "${_src}/libmp3lame/fft.c"
          "${_src}/libmp3lame/gain_analysis.c"
          "${_src}/libmp3lame/id3tag.c"
          "${_src}/libmp3lame/lame.c"
          "${_src}/libmp3lame/newmdct.c"
          "${_src}/libmp3lame/presets.c"
          "${_src}/libmp3lame/psymodel.c"
          "${_src}/libmp3lame/quantize.c"
          "${_src}/libmp3lame/quantize_pvt.c"
          "${_src}/libmp3lame/reservoir.c"
          "${_src}/libmp3lame/set_get.c"
          "${_src}/libmp3lame/tables.c"
          "${_src}/libmp3lame/takehiro.c"
          "${_src}/libmp3lame/util.c"
          "${_src}/libmp3lame/vbrquantize.c"
          "${_src}/libmp3lame/version.c"
          "${_src}/libmp3lame/mpglib_interface.c")

# config.h (this folder) replaces the configure / Makefile.MSVC generated header; the sources include it as
# <config.h> when HAVE_CONFIG_H is defined.
target_compile_definitions(vibe_mp3lame PRIVATE HAVE_CONFIG_H)
target_include_directories(vibe_mp3lame PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${_src}/libmp3lame" "${_src}/mpglib"
                           PUBLIC "${_src}/include")
set_target_properties(vibe_mp3lame PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)

# Third-party code: its warnings are not ours to fix.
if(MSVC)
  target_compile_options(vibe_mp3lame PRIVATE /W0)
else()
  target_compile_options(vibe_mp3lame PRIVATE -w)
  target_link_libraries(vibe_mp3lame PRIVATE m)
endif()

# Exported symbols: the public API list upstream ships (include/libmp3lame.sym) minus the functions this build
# does not define (the decoder API needs mpglib; lame_init_old is deprecated: still defined in lame.c but not exported).
# Linker that sees an export of an undefined symbol fails (MSVC .def, macOS exported_symbols_list), so the list
# must match exactly what is compiled.
file(STRINGS "${_src}/include/libmp3lame.sym" _vibe_lame_symbols REGEX "^[A-Za-z_][A-Za-z0-9_]*$")
list(FILTER _vibe_lame_symbols EXCLUDE REGEX "^(hip_|lame_decode|lame_init_old$)")
list(LENGTH _vibe_lame_symbols _vibe_lame_symbol_count)
if(_vibe_lame_symbol_count LESS 150)
  message(FATAL_ERROR "lame: only ${_vibe_lame_symbol_count} symbols read from ${_src}/include/libmp3lame.sym")
endif()
set(_exports_dir "${CMAKE_CURRENT_BINARY_DIR}/exports")
if(MSVC)
  list(JOIN _vibe_lame_symbols "\n  " _lines)
  file(CONFIGURE OUTPUT "${_exports_dir}/libmp3lame.def" CONTENT "EXPORTS\n  ${_lines}\n")
  target_sources(vibe_mp3lame PRIVATE "${_exports_dir}/libmp3lame.def")
elseif(APPLE)
  list(TRANSFORM _vibe_lame_symbols PREPEND "_" OUTPUT_VARIABLE _apple_symbols)
  list(JOIN _apple_symbols "\n" _lines)
  file(CONFIGURE OUTPUT "${_exports_dir}/libmp3lame.exp" CONTENT "${_lines}\n")
  target_link_options(vibe_mp3lame PRIVATE "LINKER:-exported_symbols_list,${_exports_dir}/libmp3lame.exp")
  set_property(TARGET vibe_mp3lame APPEND PROPERTY LINK_DEPENDS "${_exports_dir}/libmp3lame.exp")
else()
  list(JOIN _vibe_lame_symbols ";\n    " _lines)
  file(CONFIGURE OUTPUT "${_exports_dir}/libmp3lame.map" CONTENT "{\n  global:\n    ${_lines};\n  local: *;\n};\n")
  target_link_options(vibe_mp3lame PRIVATE "LINKER:--version-script=${_exports_dir}/libmp3lame.map")
  set_property(TARGET vibe_mp3lame APPEND PROPERTY LINK_DEPENDS "${_exports_dir}/libmp3lame.map")
endif()

if(WIN32)
  set(_vibe_lame_output_name "libmp3lame")
else()
  set(_vibe_lame_output_name "mp3lame")
endif()
# Same directory as vibe-engine / vibe-tests (single-config: <build>/bin; multi-config: <build>/bin/<Config>).
set_target_properties(
  vibe_mp3lame
  PROPERTIES OUTPUT_NAME "${_vibe_lame_output_name}"
             VERSION 0.0.0
             SOVERSION 0
             RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin"
             LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin"
             ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib"
             POSITION_INDEPENDENT_CODE ON)

# Licence texts and the source pointer (docs/THIRD_PARTY.md). VIBE_LAME_LICENSE_FILES is used by app/ to put the
# same files next to the desktop app.
set(VIBE_LAME_SOURCE_POINTER "${CMAKE_CURRENT_BINARY_DIR}/LAME-SOURCE.txt")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/LAME-SOURCE.txt.in" "${VIBE_LAME_SOURCE_POINTER}" @ONLY)
set(VIBE_LAME_LICENSE_FILES "${_src}/COPYING" "${_src}/LICENSE" "${VIBE_LAME_SOURCE_POINTER}")
set(VIBE_LAME_LICENSE_NAMES "LAME-COPYING.txt" "LAME-LICENSE.txt" "LAME-SOURCE.txt")
set(VIBE_LAME_LICENSE_FILES "${VIBE_LAME_LICENSE_FILES}" PARENT_SCOPE)
set(VIBE_LAME_LICENSE_NAMES "${VIBE_LAME_LICENSE_NAMES}" PARENT_SCOPE)

# vibe_copy_lame_runtime(<target> <directory> [WITH_LIBRARY]): after <target> is built, copies the licence files
# into <directory>/licenses/ and, with WITH_LIBRARY, the shared library itself into <directory> (under its SONAME
# file name, the name the loader looks for). <directory> may contain generator expressions.
function(vibe_copy_lame_runtime target directory)
  cmake_parse_arguments(PARSE_ARGV 2 _arg "WITH_LIBRARY" "" "")
  set(_commands)
  foreach(_file _name IN ZIP_LISTS VIBE_LAME_LICENSE_FILES VIBE_LAME_LICENSE_NAMES)
    list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_file}" "${directory}/licenses/${_name}")
  endforeach()
  if(_arg_WITH_LIBRARY)
    if(WIN32)
      set(_library_name "$<TARGET_FILE_NAME:vibe_mp3lame>")
    else()
      set(_library_name "$<TARGET_SONAME_FILE_NAME:vibe_mp3lame>")
    endif()
    list(APPEND _commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:vibe_mp3lame>"
         "${directory}/${_library_name}")
  endif()
  add_custom_command(
    TARGET ${target}
    POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${directory}/licenses" ${_commands}
    COMMENT "Copying libmp3lame licence files to ${directory}"
    VERBATIM)
endfunction()

# <bin>/licenses/ next to the library, vibe-engine and the tests.
vibe_copy_lame_runtime(vibe_mp3lame "$<TARGET_FILE_DIR:vibe_mp3lame>")
