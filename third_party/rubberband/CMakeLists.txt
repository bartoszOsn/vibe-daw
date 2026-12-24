# Rubber Band Library (GPL-2.0-or-later) as a static library, for audio warp (T-132, docs/THIRD_PARTY.md).
#
# Input (cmake/Dependencies.cmake): VIBE_RUBBERBAND_DIR (the unmodified sources at the pinned commit).
# Output: target vibe_rubberband (alias vibe::rubberband).
#
# Upstream's single-file build: built-in FFT and resampler (vDSP on Apple), no further dependency. It is compiled
# only here and used only off the audio thread (engine/audio/TimeStretch.cpp).

add_library(vibe_rubberband STATIC "${VIBE_RUBBERBAND_DIR}/single/RubberBandSingle.cpp")
add_library(vibe::rubberband ALIAS vibe_rubberband)
target_include_directories(vibe_rubberband SYSTEM PUBLIC "${VIBE_RUBBERBAND_DIR}")
target_compile_features(vibe_rubberband PRIVATE cxx_std_17)
set_target_properties(vibe_rubberband PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden
                                                 VISIBILITY_INLINES_HIDDEN ON)

# Optimised in Debug builds too: unoptimised it is slower than real time, which makes tests and debugging useless.
if(MSVC)
  # Variables of this directory only. /RTC1 cannot be combined with /O2.
  string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
  string(REPLACE "/Od" "/O2" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
  string(REPLACE "/Ob0" "/Ob2" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
  # As upstream's otherbuilds/rubberband-library.vcxproj.
  target_compile_definitions(vibe_rubberband PRIVATE __MSVC__ WIN32 _LIB NOMINMAX _USE_MATH_DEFINES)
  target_compile_options(vibe_rubberband PRIVATE /W0)
else()
  target_compile_options(vibe_rubberband PRIVATE -w $<$<CONFIG:Debug>:-O2>)
endif()

if(APPLE)
  target_link_libraries(vibe_rubberband PUBLIC "-framework Accelerate")
elseif(UNIX)
  find_package(Threads REQUIRED)
  target_link_libraries(vibe_rubberband PUBLIC Threads::Threads atomic)
endif()
