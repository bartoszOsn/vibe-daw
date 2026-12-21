/*
 * config.h for building libmp3lame (LAME 3.100) with CMake (third_party/lame/CMakeLists.txt).
 *
 * Replaces the header that LAME's autoconf `configure` (Unix) or Makefile.MSVC (configMS.h) would produce.
 * One file for every supported toolchain: GCC/Clang on Linux and macOS (x86_64, arm64) and MSVC on Windows
 * (x64). Only C99 / C11 standard headers are assumed. The build is the portable C encoder: no NASM, no SSE
 * intrinsics, no IEEE754 tricks, no decoder (mpglib), so the output is the same reference encoder everywhere.
 *
 * Part of Vibe DAW (GPLv3). LAME itself is LGPL-2.0-or-later; see docs/THIRD_PARTY.md.
 */
#ifndef VIBE_LAME_CONFIG_H
#define VIBE_LAME_CONFIG_H

/* Standard C headers. */
#define STDC_HEADERS 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_LIMITS_H 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRCHR 1
#define HAVE_MEMCPY 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#if !defined(_MSC_VER)
#define HAVE_UNISTD_H 1
#define HAVE_STRINGS_H 1
#endif

/* Fixed-width integer types come from <stdint.h> (MSVC 2015+, GCC, Clang). */
#include <stdint.h>
#define HAVE_INT8_T 1
#define HAVE_INT16_T 1
#define HAVE_INT32_T 1
#define HAVE_INT64_T 1
#define HAVE_UINT8_T 1
#define HAVE_UINT16_T 1
#define HAVE_UINT32_T 1
#define HAVE_UINT64_T 1

/* IEEE floating-point types used by LAME's headers (the autoconf template typedefs them the same way). */
typedef float ieee754_float32_t;
typedef double ieee754_float64_t;
typedef long double ieee854_float80_t;

/* Type sizes (all supported targets are LP64 or LLP64 with 32-bit int). */
#define SIZEOF_SHORT 2
#define SIZEOF_UNSIGNED_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_UNSIGNED_INT 4
#define SIZEOF_FLOAT 4
#define SIZEOF_DOUBLE 8
#define SIZEOF_LONG_LONG 8
#define SIZEOF_UNSIGNED_LONG_LONG 8
#if defined(_WIN32)
#define SIZEOF_LONG 4
#define SIZEOF_UNSIGNED_LONG 4
#else
#define SIZEOF_LONG 8
#define SIZEOF_UNSIGNED_LONG 8
#endif

/* Package information (configure.in). */
#define PACKAGE "lame"
#define PACKAGE_NAME "lame"
#define PACKAGE_VERSION "3.100"
#define PACKAGE_STRING "lame 3.100"
#define PACKAGE_TARNAME "lame"
#define PACKAGE_BUGREPORT "lame-dev@lists.sf.net"
#define VERSION "3.100"

/* Compiler has function prototypes. */
#define PROTOTYPES 1

/* Faster log() implementation with enough precision (the default of both upstream builds). */
#define USE_FAST_LOG 1

/* We are building the library itself (configMS.h sets this too). */
#define LAME_LIBRARY_BUILD 1

#if defined(_MSC_VER)
/* LAME's sources use the classic CRT names (strcpy, fopen, ...). */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#endif

#endif /* VIBE_LAME_CONFIG_H */
