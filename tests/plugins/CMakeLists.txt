# Test VST3 plugins (T-038), built with the tests (VIBE_BUILD_TESTS) on Linux, Windows and macOS.
#
#   VibeTestSynth  instrument: deterministic sine per note, velocity-scaled, `gain` parameter, two programs
#   VibeTestGain   effect: `gainDb` parameter (-60..+12 dB), state save/restore
#   VibeTestTypes  effect (passes audio through): choice, on/off, Hz and unclear parameters (T-126)
#   VibeTestSidechain  effect with a sidechain input bus: output = input + 0.5 * sidechain (T-136)
#   VibeTestSidechainSynth  instrument with a sidechain input bus: output = sine per note + 0.5 * sidechain (T-138)
#   VibeTestOutputs  instrument with five named outputs, one mono and one off by default; the note picks the output (T-137)
#   VibeTestCrash  crashes on instantiation; only for plugin scan robustness tests (load it in a child process)
#
# Bundles (known paths, exposed to the C++ tests as compile definitions by vibe_add_test_plugin_paths()):
#   <build>/test-plugins/<Config>/VST3/VibeTestSynth.vst3 and VibeTestGain.vst3  (VIBE_TEST_PLUGINS_DIR)
#   <build>/test-plugins-crash/<Config>/VST3/VibeTestCrash.vst3                    (VIBE_TEST_CRASH_PLUGINS_DIR)
#   <build>/test-plugins-types/<Config>/VST3/VibeTestTypes.vst3                    (VIBE_TEST_TYPES_PLUGINS_DIR)
#   <build>/test-plugins-sidechain/<Config>/VST3/VibeTestSidechain.vst3 and VibeTestSidechainSynth.vst3
#                                                                                 (VIBE_TEST_SIDECHAIN_PLUGINS_DIR)
#   <build>/test-plugins-outputs/<Config>/VST3/VibeTestOutputs.vst3                (VIBE_TEST_OUTPUTS_PLUGINS_DIR)
# VibeTestTypes, VibeTestSidechain and VibeTestOutputs have their own folders because tests check the exact contents of the
# regular one.
# VibeTestCrash has its own folder so that scanning the regular test plugin folder never touches it.
#
# Each plugin compiles its own copy of the JUCE modules it uses (JUCE plugin defines differ per plugin).
# Nothing is copied into the user's system plugin folders (COPY_PLUGIN_AFTER_BUILD FALSE). No VST2 SDK is
# used (JUCE_VST3_CAN_REPLACE_VST2=0). The VST3 manifest step (moduleinfo.json, which runs JUCE's
# juce_vst3_helper on the built plugin) stays on for the working plugins and is off for VibeTestCrash,
# so the build never loads the crashing plugin.

# vibe_add_test_plugin(<name> <plugin code> <output root> [juce_add_plugin options...])
function(vibe_add_test_plugin name code output_root)
  juce_add_plugin(
    ${name}
    PRODUCT_NAME "${name}"
    COMPANY_NAME "Vibe DAW"
    BUNDLE_ID "org.vibedaw.test.${name}"
    PLUGIN_MANUFACTURER_CODE Vibe
    PLUGIN_CODE ${code}
    FORMATS VST3
    COPY_PLUGIN_AFTER_BUILD FALSE
    VERSION "${PROJECT_VERSION}"
    ${ARGN})
  target_sources(${name} PRIVATE "${name}.cpp")
  target_compile_features(${name} PRIVATE cxx_std_20)
  target_compile_definitions(
    ${name}
    PUBLIC JUCE_VST3_CAN_REPLACE_VST2=0
           JUCE_WEB_BROWSER=0
           JUCE_USE_CURL=0
           JUCE_DISABLE_JUCE_VERSION_PRINTING=1
           JUCE_STRICT_REFCOUNTEDPOINTER=1)
  target_link_libraries(
    ${name}
    PRIVATE juce::juce_audio_processors juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
  # The plugin wrapper (<name>_VST3) reads its output folder from the shared code target: the bundle lands in
  # <output_root>/<Config>/VST3/<name>.vst3.
  set_target_properties(${name} PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${output_root}/$<CONFIG>")
  # T-103: juce_add_plugin() hides C and C++ symbols only; on macOS the JUCE modules compile as Objective-C++
  # (.mm), which kept default visibility, so the bundle exported its JUCE code. dyld coalesces exported weak
  # definitions (inline functions, templates) across images, so the plugin ran the host's or another plugin's
  # copy of JUCE code (e.g. a juce::String built around the host's empty string, freed by the plugin's own
  # String code: SIGABRT "pointer being freed was not allocated"). Hide the Objective-C(++) symbols too.
  set_target_properties(${name} ${name}_VST3 PROPERTIES OBJC_VISIBILITY_PRESET hidden OBJCXX_VISIBILITY_PRESET
                                                                                     hidden)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
    # JUCE's VST3 SDK headers use MSVC/clang pragmas.
    target_compile_options(${name} PUBLIC -Wno-unknown-pragmas)
  endif()
endfunction()

vibe_add_test_plugin(VibeTestSynth VTsy "${PROJECT_BINARY_DIR}/test-plugins" IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE
                     VST3_CATEGORIES Instrument Synth)
vibe_add_test_plugin(VibeTestGain VTgn "${PROJECT_BINARY_DIR}/test-plugins" VST3_CATEGORIES Fx)
vibe_add_test_plugin(VibeTestTypes VTty "${PROJECT_BINARY_DIR}/test-plugins-types" VST3_CATEGORIES Fx)
vibe_add_test_plugin(VibeTestSidechain VTsc "${PROJECT_BINARY_DIR}/test-plugins-sidechain" VST3_CATEGORIES Fx)
vibe_add_test_plugin(VibeTestSidechainSynth VTss "${PROJECT_BINARY_DIR}/test-plugins-sidechain" IS_SYNTH TRUE
                     NEEDS_MIDI_INPUT TRUE VST3_CATEGORIES Instrument Synth)
vibe_add_test_plugin(VibeTestOutputs VTou "${PROJECT_BINARY_DIR}/test-plugins-outputs" IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE
                     VST3_CATEGORIES Instrument Drum)
vibe_add_test_plugin(VibeTestCrash VTcr "${PROJECT_BINARY_DIR}/test-plugins-crash" VST3_CATEGORIES Fx
                     VST3_AUTO_MANIFEST FALSE)

# All bundles are built whenever the C++ tests are built.
add_custom_target(vibe-test-plugins DEPENDS VibeTestSynth_VST3 VibeTestGain_VST3 VibeTestTypes_VST3 VibeTestSidechain_VST3
                                          VibeTestSidechainSynth_VST3 VibeTestOutputs_VST3 VibeTestCrash_VST3)

# Gives <target> the bundle locations as string compile definitions.
function(vibe_add_test_plugin_paths target)
  add_dependencies(${target} vibe-test-plugins)
  target_compile_definitions(
    ${target} PRIVATE VIBE_TEST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/test-plugins/$<CONFIG>/VST3"
                      VIBE_TEST_TYPES_PLUGINS_DIR="${PROJECT_BINARY_DIR}/test-plugins-types/$<CONFIG>/VST3"
                      VIBE_TEST_SIDECHAIN_PLUGINS_DIR="${PROJECT_BINARY_DIR}/test-plugins-sidechain/$<CONFIG>/VST3"
                      VIBE_TEST_OUTPUTS_PLUGINS_DIR="${PROJECT_BINARY_DIR}/test-plugins-outputs/$<CONFIG>/VST3"
                      VIBE_TEST_CRASH_PLUGINS_DIR="${PROJECT_BINARY_DIR}/test-plugins-crash/$<CONFIG>/VST3")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(${target} PRIVATE VIBE_TEST_HANG_PLUGINS_DIR="${PROJECT_BINARY_DIR}/test-plugins-hang/VST3")
  endif()
endfunction()

# VibeTestHang (Linux only, T-039): a "VST3 bundle" whose library hangs forever while it is loaded, for scanner
# watchdog and orphan tests. Built as a plain shared library straight into the bundle layout
# <build>/test-plugins-hang/VST3/VibeTestHang.vst3/Contents/<arch>-linux/VibeTestHang.so (VIBE_TEST_HANG_PLUGINS_DIR).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_library(VibeTestHang MODULE VibeTestHang.cpp)
  set_target_properties(
    VibeTestHang
    PROPERTIES PREFIX ""
               LIBRARY_OUTPUT_DIRECTORY
               "${PROJECT_BINARY_DIR}/test-plugins-hang/VST3/VibeTestHang.vst3/Contents/${CMAKE_SYSTEM_PROCESSOR}-linux")
  add_dependencies(vibe-test-plugins VibeTestHang)
endif()
