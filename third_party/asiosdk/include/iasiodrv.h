// Vibe DAW (T-117), GPLv3: the header JUCE includes for its ASIO device type (juce_audio_devices.cpp,
// `#include <iasiodrv.h>` under JUCE_ASIO). Only this folder is on the include path (Windows only,
// engine/CMakeLists.txt); it includes the unmodified Steinberg ASIO SDK 2.3.5 headers in ../common.
//
// ASIO SDK 2.3.5 declares `typedef int32_t ASIOInt32;` (earlier SDKs: `long`). JUCE 8's juce_ASIO_windows.cpp still
// uses `long` for every ASIOInt32 (getChannels (long*, long*), callbacks taking long), which does not compile against
// int32_t (int on MSVC). On Windows (LLP64) long and int32_t are both 32-bit signed integers with the same ABI, so
// ASIOInt32 is declared as long here, as in the SDKs JUCE was written for, without patching the vendored SDK files
// (scripts/check-asio-sdk.py checks they are byte-identical to the SDK zip) or JUCE.
#pragma once

#if !defined(_WIN32)
#error "The ASIO SDK is only used on Windows (JUCE_ASIO)"
#endif

#include <cstdint> // before the macro below, so the standard int32_t typedefs are untouched

static_assert (sizeof (long) == sizeof (std::int32_t), "ASIOInt32 must stay a 32-bit integer");

#pragma push_macro("int32_t")
#undef int32_t
#define int32_t long
#include "../common/iasiodrv.h"
#pragma pop_macro("int32_t")
