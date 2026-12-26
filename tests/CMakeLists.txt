# C++ unit tests (Catch2 v3). Each TEST_CASE is registered as its own CTest test.

include(Catch)

# T-038: test VST3 plugins (VibeTestSynth, VibeTestGain, VibeTestCrash); vibe_add_test_plugin_paths().
add_subdirectory(plugins)

# windows.h (which the IXWebSocket headers include) must not define its min and max macros: they break std::max in the
# tests. For every target of this folder; after plugins/, which compiles JUCE modules that define NOMINMAX themselves.
if(WIN32)
  add_compile_definitions(NOMINMAX)
endif()

add_executable(vibe-tests unit/EngineInfoTests.cpp unit/EngineConstructionTests.cpp
                          unit/OfflineRenderTests.cpp unit/CommandDispatcherTests.cpp
                          unit/GoldenCompareTests.cpp unit/JsonRpcTests.cpp
                          unit/RpcServerTests.cpp unit/ProjectFileTests.cpp
                          support/GoldenCompare.cpp
                          support/JuceAssertionListener.cpp)
# T-009: track commands.
target_sources(vibe-tests PRIVATE unit/TrackCommandsTests.cpp)
# T-015: MIDI clip and note commands.
target_sources(vibe-tests PRIVATE unit/ClipCommandsTests.cpp)
# T-019: note editing commands (notes.update, notes.quantize, notes.transpose).
target_sources(vibe-tests PRIVATE unit/NoteEditCommandsTests.cpp)
# T-156: notes.split, notes.humanize and its preview.
target_sources(vibe-tests PRIVATE unit/HumanizeTests.cpp)
# T-020: clip editing commands.
target_sources(vibe-tests PRIVATE unit/ClipEditCommandsTests.cpp)
# T-018: per-process temp root (support/ProcessTempRoot) and its tests.
target_sources(vibe-tests PRIVATE support/ProcessTempRoot.cpp unit/ProcessTempRootTests.cpp)
# T-103: engine temp and application data folders (vibe/Paths.h).
target_sources(vibe-tests PRIVATE unit/PathsTests.cpp)
# T-090: real-time null audio device.
target_sources(vibe-tests PRIVATE unit/NullAudioDeviceTests.cpp)
# T-098: the null device does not raise the process priority class (Windows; skipped elsewhere).
target_sources(vibe-tests PRIVATE unit/ProcessPriorityTests.cpp)
# T-114: the patched JUCE Linux event loop (cmake/Dependencies.cmake) skips callbacks unregistered mid-batch.
target_sources(vibe-tests PRIVATE unit/LinuxEventLoopTests.cpp)
# T-215: message loops inside a message (JUCE patched on Windows and macOS), and the time measurement of tests with a
# limit.
target_sources(vibe-tests PRIVATE unit/NestedMessageLoopTests.cpp support/OwnTime.cpp unit/OwnTimeTests.cpp)
# T-016: transport commands.
target_sources(vibe-tests PRIVATE unit/TransportCommandsTests.cpp)
# T-012: desktop app logic that does not need a WebView (app/core).
target_sources(vibe-tests PRIVATE unit/AppCoreTests.cpp)
# T-035: desktop bridge (window.vibeNative) logic and --smoke-test=bridge.
target_sources(vibe-tests PRIVATE unit/NativeBridgeTests.cpp)
# T-096: ASCII JSON payloads across the WebView bridge (non-ASCII text on Linux).
target_sources(vibe-tests PRIVATE unit/WebViewJsonTests.cpp)
# T-017: device.addInstrument and the built-in synth (golden renders).
target_sources(vibe-tests PRIVATE unit/DeviceCommandsTests.cpp)
# EngineHost shutdown stops Tracktion's background job threads (Windows CI thread-stop timeout).
target_sources(vibe-tests PRIVATE unit/EngineShutdownTests.cpp)
# T-089: project.render (offline render command).
target_sources(vibe-tests PRIVATE unit/RenderCommandsTests.cpp)
# T-083: export.audio (WAV export: bit depth, effect tail, normalize, dither).
target_sources(vibe-tests PRIVATE unit/ExportAudioTests.cpp)
# T-092: libmp3lame shared library (encode with the LAME API, decode with JUCE's MP3 reader; licence files).
target_sources(vibe-tests PRIVATE unit/LameTests.cpp)
# T-084: export.audio format "mp3" (LAME CBR, ID3v2.3 title/artist, LAME tag; decoded with JUCE).
target_sources(vibe-tests PRIVATE unit/Mp3ExportTests.cpp)

# T-021: audio file import (golden renders; fixtures generated in temp folders).
target_sources(vibe-tests PRIVATE unit/AudioImportTests.cpp)
# T-022: audio clip properties.
target_sources(vibe-tests PRIVATE unit/AudioClipPropertiesTests.cpp)
# T-023: waveform peaks query (clip.getPeaks).
target_sources(vibe-tests PRIVATE unit/AudioPeaksTests.cpp)
# T-047: mixer channel commands (volume, pan, mute, solo).
target_sources(vibe-tests PRIVATE unit/MixerCommandsTests.cpp)
# T-079: project versions.
target_sources(vibe-tests PRIVATE unit/VersionCommandsTests.cpp)
# T-086: autosave and crash recovery
target_sources(vibe-tests PRIVATE unit/AutosaveTests.cpp)
# T-080: A/B comparison of versions.
target_sources(vibe-tests PRIVATE unit/VersionABTests.cpp)
# T-081: version diff.
target_sources(vibe-tests PRIVATE unit/VersionDiffTests.cpp)
# T-144: bypass, mute, seek and loop of the built-in instruments in the real playback graph.
target_sources(vibe-tests PRIVATE unit/InstrumentPlaybackTests.cpp)
# T-163: measured response of the EQ (table shared with the UI's curve).
target_sources(vibe-tests PRIVATE unit/EqResponseTests.cpp)
# T-164: measured curves of the filter and the compressor, likewise.
target_sources(vibe-tests PRIVATE unit/PanelCurveTests.cpp)
target_include_directories(vibe-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
# ixwebsocket: RpcServerTests uses its client to talk to an in-process RpcServer.
target_link_libraries(vibe-tests PRIVATE vibe::app_core vibe::engine Catch2::Catch2WithMain ixwebsocket::ixwebsocket
                                         juce::juce_recommended_warning_flags)
target_compile_definitions(vibe-tests PRIVATE VIBE_EXPECTED_VERSION="${PROJECT_VERSION}"
                                              VIBE_GOLDENS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/goldens"
                                              VIBE_SCHEMA_DIR="${PROJECT_SOURCE_DIR}/schema")
# MSVC deprecates std::getenv (C4996); the tests only read variables on the main thread.
target_compile_definitions(vibe-tests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>)
set_target_properties(vibe-tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")

# PRE_TEST discovery: test cases are listed when ctest runs, not at build time, so a build never
# fails because the test binary cannot start.
# Catch2 lists tests in a random order by default. CI gives each test job every second test of the list, so the order
# must be the same in every job: otherwise the parts overlap and some tests run in none of them.
set(VIBE_TEST_LIST_ORDER "--order=decl")
catch_discover_tests(vibe-tests TEST_SPEC ${VIBE_TEST_LIST_ORDER} DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 120)
# T-213: tests that run alone. After the discovery above, which adds them. (Not with a TEST_SPEC of their own: Catch2 uses
# only the first item of TEST_SPEC, so the order would be lost.)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AloneTests.cmake")

# Command schema tests (T-004): generated types and (de)serializers. Links only vibe_schema (no JUCE),
# so it builds in seconds.
add_executable(vibe-schema-tests unit/SchemaRoundTripTests.cpp)
target_link_libraries(vibe-schema-tests PRIVATE vibe::schema Catch2::Catch2WithMain
                                                juce::juce_recommended_warning_flags)
set_target_properties(vibe-schema-tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
if(MSVC)
  # The round-trip test instantiates every generated schema type (C1128 without /bigobj).
  target_compile_options(vibe-schema-tests PRIVATE /bigobj)
endif()
catch_discover_tests(vibe-schema-tests TEST_SPEC ${VIBE_TEST_LIST_ORDER} DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 120)

# Process-level tests of the vibe-engine executable.
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# T-006 AC1: `vibe-engine --headless` stays alive without audio device/display, exits 0 on SIGTERM/SIGINT/SIGHUP (T-210).
add_test(NAME "T-006 AC1 vibe-engine --headless stays alive and exits cleanly"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_headless.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-006 AC1 vibe-engine --headless stays alive and exits cleanly" PROPERTIES TIMEOUT 60)

# T-010: `--exit-on-stdin-eof` stops the headless engine when its parent (the MCP server) closes stdin or dies.
add_test(NAME "T-010 vibe-engine --exit-on-stdin-eof exits cleanly on stdin EOF"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_stdin_eof.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-010 vibe-engine --exit-on-stdin-eof exits cleanly on stdin EOF" PROPERTIES TIMEOUT 60)

# T-007: JSON-RPC over WebSocket against a real `vibe-engine --headless --port 0` (Python 3 standard
# library client, tests/rpc/wsclient.py), including Host/Origin policy, message size and stalled-client
# limits. Can also be run directly:
#   python3 tests/rpc/test_rpc_server.py build/linux-debug/bin/vibe-engine
add_test(NAME "T-007 RPC server integration (AC1 AC2 AC3)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_rpc_server.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-007 RPC server integration (AC1 AC2 AC3)" PROPERTIES TIMEOUT 120)

# T-016 AC1: transport over RPC against `vibe-engine --headless` (real-time null device): the position advances
# while playing (timing tolerance) and not after stop; track.create during playback does not stop it.
# T-091 AC2: transport.get reports the null audio output (no system device in headless mode).
add_test(NAME "T-016 transport RPC integration (AC1)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_transport.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-016 transport RPC integration (AC1)" PROPERTIES TIMEOUT 120)

# T-089 AC1: project.render over RPC against `vibe-engine --headless` matches vibe::renderToWav of the same Edit.
# vibe-render-reference opens the project the test saved and renders it with the library function directly.
add_executable(vibe-render-reference tools/RenderReference.cpp)
target_link_libraries(vibe-render-reference PRIVATE vibe::engine juce::juce_recommended_warning_flags)
set_target_properties(vibe-render-reference PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
add_test(NAME "T-089 AC1 project.render over RPC matches renderToWav"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_render.py"
                 $<TARGET_FILE:vibe-engine> $<TARGET_FILE:vibe-render-reference>)
set_tests_properties("T-089 AC1 project.render over RPC matches renderToWav" PROPERTIES TIMEOUT 120)

# T-024: engine-enforced access levels (dispatcher, JSON-RPC, connection policy).
target_sources(vibe-tests PRIVATE unit/AccessLevelTests.cpp)
# T-028: edit.batch
target_sources(vibe-tests PRIVATE unit/EditBatchTests.cpp)
# T-207: everybody else during a long batch
target_sources(vibe-tests PRIVATE unit/BatchResponsivenessTests.cpp)
# T-213: everybody else during a render or an analysis
target_sources(vibe-tests PRIVATE unit/RenderResponsivenessTests.cpp)
target_sources(vibe-tests PRIVATE unit/ClipSetStartTests.cpp)
# T-137: layers of an instrument (prototype)
target_sources(vibe-tests PRIVATE unit/InstrumentLayerTests.cpp)
# T-119: clip looping
target_sources(vibe-tests PRIVATE unit/ClipLoopTests.cpp)
# T-121: joining clips
target_sources(vibe-tests PRIVATE unit/ClipJoinTests.cpp unit/ResampledPlaybackTests.cpp)
# T-132: audio warp
target_sources(vibe-tests PRIVATE unit/ClipWarpTests.cpp)
# T-120: edits of looped MIDI clips while they play
target_sources(vibe-tests PRIVATE unit/ClipLoopPlaybackTests.cpp)
# T-133: tempo detection (the pitch of clips is tested in ClipWarpTests.cpp)
target_sources(vibe-tests PRIVATE unit/TempoDetectionTests.cpp)
# T-132: quitting during a render or a stretch, and stretched copies left by a crash.
add_test(NAME "T-132 quitting during renders and stale stretched audio (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_warp.py" $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-132 quitting during renders and stale stretched audio (RPC integration)" PROPERTIES TIMEOUT 240)

# T-122: track groups; fixtures/mvp is a project saved by the MVP engine (before T-122) with its project.get.
target_sources(vibe-tests PRIVATE unit/TrackGroupTests.cpp)
target_sources(vibe-tests PRIVATE unit/TrackDuplicateTests.cpp)
target_sources(vibe-tests PRIVATE unit/SidechainTests.cpp) # T-136
# T-211: values played by automation in copies, saved projects, versions and presets.
target_sources(vibe-tests PRIVATE unit/PlayedValueTests.cpp)
target_compile_definitions(vibe-tests PRIVATE VIBE_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

# T-123: reads from audio files that are not open yet.
target_sources(vibe-tests PRIVATE unit/AudioFileReadTests.cpp)

# T-193: the first samples after playback starts.
target_sources(vibe-tests PRIVATE unit/PlaybackStartTests.cpp)

# T-050: level metering (LevelMeter, track/master meters, mixer.getMeters).
target_sources(vibe-tests PRIVATE unit/MeterTests.cpp)
# T-125: live notes on a track's instrument (AC2 over a connection in RpcServerTests.cpp, AC3 in RecordingTests.cpp).
target_sources(vibe-tests PRIVATE unit/LiveNoteTests.cpp)
# T-127: live data of devices and tracks (connections in RpcServerTests.cpp).
target_sources(vibe-tests PRIVATE unit/LiveWatchTests.cpp)
# T-060: loudness and level statistics (EBU Tech 3341/3342 reference cases).
target_sources(vibe-tests PRIVATE unit/LevelStatsTests.cpp)
# T-061: spectral band analysis.
target_sources(vibe-tests PRIVATE unit/SpectrumStatsTests.cpp)
# T-062: spectrogram PNG.
target_sources(vibe-tests PRIVATE unit/SpectrogramTests.cpp)
# T-062 AC3: the spectrogram renders without a display. Runs the AC3 test case again with DISPLAY and WAYLAND_DISPLAY
# removed from the environment (VIBE_REQUIRE_NO_DISPLAY makes the test check that) and saves the sample PNG under
# <build>/test-output/T-062/ (the path is printed in the CI log).
add_test(NAME "T-062 AC3 spectrogram headless (DISPLAY unset)"
         COMMAND $<TARGET_FILE:vibe-tests> "T-062 AC3 spectrogram renders without a display and writes the sample image"
                 --success)
set_tests_properties(
  "T-062 AC3 spectrogram headless (DISPLAY unset)"
  PROPERTIES TIMEOUT 120
             ENVIRONMENT_MODIFICATION
             "DISPLAY=unset:;WAYLAND_DISPLAY=unset:;VIBE_REQUIRE_NO_DISPLAY=set:1;VIBE_SPECTROGRAM_SAMPLE_DIR=set:${PROJECT_BINARY_DIR}/test-output/T-062")

# T-050 AC1 AC2: meters and the mixer.meters notification over RPC against `vibe-engine --headless` (real-time null
# device): synth track loud, silent track -inf; 15-30 notifications per second while playing, none 500 ms after stop.
add_test(NAME "T-050 meters RPC integration (AC1 AC2)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_meters.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-050 meters RPC integration (AC1 AC2)" PROPERTIES TIMEOUT 120)

# T-127: live.data to a client that does not read, against `vibe-engine --headless`.
add_test(NAME "T-127 live data RPC integration (slow client)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_live_data.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-127 live data RPC integration (slow client)" PROPERTIES TIMEOUT 120)

# T-086 AC1: SIGKILL the engine after the last edit, restart it with the same settings folder: recovery.list offers the
# work and recovery.restore brings back project.get. One case follows the AC wording (default 2 min interval, kill
# 2 min + 5 s after the last edit, ~2.5 min), one uses a 1 s interval set through settings.set.
# LABELS slow: `ctest -LE slow` leaves it out of quick local runs; CI and the full suite run it.
add_test(NAME "T-086 AC1 crash recovery after SIGKILL (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recovery.py"
                 $<TARGET_FILE:vibe-engine> -k test_ac1)
set_tests_properties("T-086 AC1 crash recovery after SIGKILL (RPC integration)" PROPERTIES TIMEOUT 420 LABELS slow)
add_test(NAME "T-086 recovery.restore keeps unsaved changes (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recovery.py"
                 $<TARGET_FILE:vibe-engine> -k test_restore)
set_tests_properties("T-086 recovery.restore keeps unsaved changes (RPC integration)" PROPERTIES TIMEOUT 120)
add_test(NAME "T-191 AC1 the engine shuts down cleanly after its parent died (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recovery.py"
                 $<TARGET_FILE:vibe-engine> -k test_t191)
set_tests_properties("T-191 AC1 the engine shuts down cleanly after its parent died (RPC integration)"
                     PROPERTIES TIMEOUT 120)

# T-024 AC1: read-only connections against a real `vibe-engine --headless --port 0`, iterating schema/commands.
add_test(NAME "T-024 read-only RPC connections integration (AC1 AC3)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_permissions.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-024 read-only RPC connections integration (AC1 AC3)" PROPERTIES TIMEOUT 120)

# T-063 AC3 AC4: analysis.analyze over RPC (full and read-only connections), no project.changed, folder cleanup.
add_test(NAME "T-063 analysis.analyze RPC integration (AC3 AC4)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_analysis.py" $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-063 analysis.analyze RPC integration (AC3 AC4)" PROPERTIES TIMEOUT 180)

# T-069: test audio and MIDI input devices (AC3 input monitor tap; AC1/AC2 at EngineHost level).
target_sources(vibe-tests PRIVATE unit/TestDevicesTests.cpp)
# T-069 AC1 AC2: `vibe-engine --headless --test-devices` lists the test audio input and the virtual MIDI input; without
# the flag (also after a killed test-device run with the same settings folder) neither exists.
add_test(NAME "T-069 test devices RPC integration (AC1 AC2)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_test_devices.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-069 test devices RPC integration (AC1 AC2)" PROPERTIES TIMEOUT 120)

# T-070: audio and MIDI device settings commands (AC1-AC3 at command level, stored choice, test-device follow-ups).
target_sources(vibe-tests PRIVATE unit/AudioDeviceCommandsTests.cpp)
# T-117: single-device types (ASIO-like) through audio.getDevices / audio.setDevice; the smoke test's device types line.
target_sources(vibe-tests PRIVATE unit/SingleDeviceTypeTests.cpp)
# T-070 AC1-AC3 through `vibe-engine --headless --test-devices --settings-dir`.
add_test(NAME "T-070 audio device settings RPC integration (AC1 AC2 AC3)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_audio_devices.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-070 audio device settings RPC integration (AC1 AC2 AC3)" PROPERTIES TIMEOUT 180)

# T-071: track inputs, arm and monitoring (AC1 per command, AC2 monitoring the test audio input in the track meter).
target_sources(vibe-tests PRIVATE unit/TrackInputTests.cpp)
target_sources(vibe-tests PRIVATE unit/MidiControllerTests.cpp) # T-190
# T-071 AC2 through `vibe-engine --headless --test-devices --test-audio-input`.
add_test(NAME "T-071 track input monitoring RPC integration (AC2)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_track_inputs.py"
                 $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-071 track input monitoring RPC integration (AC2)" PROPERTIES TIMEOUT 120)

# T-091: default audio output (AudioDeviceMode::system, null fallback, transport.get audioOutput).
target_sources(vibe-tests PRIVATE unit/AudioOutputTests.cpp)

# T-038: the test VST3 plugins, hosted with juce::VST3PluginFormat (VIBE_TEST_PLUGINS_DIR).
target_sources(vibe-tests PRIVATE unit/TestPluginTests.cpp)
vibe_add_test_plugin_paths(vibe-tests)

# T-038: VibeTestCrash crashes on instantiation, checked in a child process (JUCE's juce_vst3_helper, which
# instantiates a bundle's classes) with VibeTestGain as the control.
if(TARGET juce_vst3_helper)
  add_test(NAME "T-038 VibeTestCrash crashes on instantiation in a child process"
           COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_crash_plugin.py"
                   $<TARGET_FILE:juce_vst3_helper> "${PROJECT_BINARY_DIR}/test-plugins/$<CONFIG>/VST3/VibeTestGain.vst3"
                   "${PROJECT_BINARY_DIR}/test-plugins-crash/$<CONFIG>/VST3/VibeTestCrash.vst3")
  set_tests_properties("T-038 VibeTestCrash crashes on instantiation in a child process" PROPERTIES TIMEOUT 120)
endif()

# T-039: plugin scanning in child processes and the plugin catalogue (plugins.scan, plugins.list). The scanner child
# is vibe-engine (its --plugin-scan-worker mode), so the tests need it built.
target_sources(vibe-tests PRIVATE unit/PluginCatalogueTests.cpp)
add_dependencies(vibe-tests vibe-engine)
target_compile_definitions(vibe-tests PRIVATE VIBE_ENGINE_EXE="$<TARGET_FILE:vibe-engine>")
# T-148: sample folders, background index and search (samples.*); AC1-AC3 also through `vibe-engine --headless`.
target_sources(vibe-tests PRIVATE unit/SampleLibraryTests.cpp unit/SettingsFileTests.cpp)
add_test(NAME "T-148 sample folders RPC integration (AC1 AC2 AC3)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_samples.py" $<TARGET_FILE:vibe-engine>)
set_tests_properties("T-148 sample folders RPC integration (AC1 AC2 AC3)" PROPERTIES TIMEOUT 120)
# T-099: app.getMcpInfo (engine URL, MCP server lookup); T-100: --smoke-test=mcp-info check.
target_sources(vibe-tests PRIVATE unit/McpInfoTests.cpp)
# T-221: the two kinds of the desktop app, engine errors for the page's console, the WebView2 patch of both channels.
target_sources(vibe-tests PRIVATE unit/AppChannelTests.cpp unit/EngineLogForwarderTests.cpp)
set_source_files_properties(unit/AppChannelTests.cpp PROPERTIES COMPILE_DEFINITIONS
                            "VIBE_EXPECTED_CHANNEL=\"${VIBE_CHANNEL}\"")
add_test(NAME "T-221 AC2 WebView2 patch: DevTools only in staging"
         COMMAND "${CMAKE_COMMAND}" "-DPATCHED_DIR=${CMAKE_BINARY_DIR}/_vibe_patched/juce_gui_extra" -P
                 "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckWebViewDevToolsPatch.cmake")
# T-157: the browser's menu and shortcuts are off in the WebView of every app.
add_test(NAME "T-157 AC2 WebView patches: no browser menu and shortcuts on Windows and macOS"
         COMMAND "${CMAKE_COMMAND}" "-DPATCHED_DIR=${CMAKE_BINARY_DIR}/_vibe_patched/juce_gui_extra" -P
                 "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckWebViewMenuPatch.cmake")
# T-040: device chain commands with the built-in synth and the scanned test VST3 plugins (golden renders).
target_sources(vibe-tests PRIVATE unit/DeviceChainTests.cpp)
# T-049: the master channel (volume, pan, device chain; trackId "master").
target_sources(vibe-tests PRIVATE unit/MasterChannelTests.cpp)
# T-041: device parameters (built-in synth and test VST3 plugins).
target_sources(vibe-tests PRIVATE unit/DeviceParameterTests.cpp)
# T-128: the synth's oscillators, envelopes, filter and presets.
target_sources(vibe-tests PRIVATE unit/SynthTests.cpp)
# T-144: the drum synth and drumSynth.getWaveform.
target_sources(vibe-tests PRIVATE unit/DrumSynthTests.cpp)
# T-126: parameter types, choices, defaults and values given as text (built-in devices, VibeTestTypes).
target_sources(vibe-tests PRIVATE unit/ParameterTypeTests.cpp)
# T-048: return tracks and sends.
target_sources(vibe-tests PRIVATE unit/ReturnSendTests.cpp)
# T-042: plugin state persistence and presets (device.listPresets, device.loadPreset).
target_sources(vibe-tests PRIVATE unit/DevicePresetTests.cpp)
# T-046: built-in audio effects (goldens, EQ and compressor measurements, parameters).
target_sources(vibe-tests PRIVATE unit/BuiltinEffectsTests.cpp)
# T-146: tempo-synced delay (note values, tempo changes live and offline, old projects).
target_sources(vibe-tests PRIVATE unit/DelaySyncTests.cpp)
# T-045: built-in instruments (Sampler: sampler.setSounds, sampler.getSounds).
target_sources(vibe-tests PRIVATE unit/SamplerTests.cpp)
# T-147: commands for single sampler sounds.
target_sources(vibe-tests PRIVATE unit/SamplerEditTests.cpp)
# T-044: plugin editor windows (device.openEditor / device.closeEditor) with a test editor host.
target_sources(vibe-tests PRIVATE unit/PluginEditorTests.cpp)
# T-059: analysis render targets (a track, a set of tracks, the master) on a copy of the Edit.
target_sources(vibe-tests PRIVATE unit/AnalysisRenderTests.cpp)
# T-206: renders, exports and analyses with a latent plugin.
target_sources(vibe-tests PRIVATE unit/LatentRenderTests.cpp)
# T-063: analysis.analyze (levels, bands, spectrogram of the master or tracks; output folder; errors).
target_sources(vibe-tests PRIVATE unit/AnalyzeCommandTests.cpp)
# T-150: analysis.masking (tracks that hide each other).
target_sources(vibe-tests PRIVATE unit/MaskingTests.cpp)
# T-064: text description of analysis results (rules, determinism, length, schema sync).
target_sources(vibe-tests PRIVATE unit/AnalysisDescriptionTests.cpp)
# T-065: analysis.audition (a plugin or preset alone in a temporary edit; reference phrase and signal).
target_sources(vibe-tests PRIVATE unit/AuditionCommandTests.cpp)
# T-077: automation commands (volume/pan/send/device parameter curves, renders, golden, undo, save/open).
target_sources(vibe-tests PRIVATE unit/AutomationTests.cpp)
# T-216: automation points edited while the audio thread plays them.
target_sources(vibe-tests PRIVATE unit/AutomationRaceTests.cpp)
# T-101: live control gestures (one undo step per gesture, abandoned gestures closed).
target_sources(vibe-tests PRIVATE unit/GestureTests.cpp)
# T-197: undo and redo of random overlapping gestures of several clients (fixed seeds).
target_sources(vibe-tests PRIVATE unit/GestureRandomTests.cpp)
target_sources(vibe-tests PRIVATE unit/MixerAdjustTests.cpp)
# T-102: live breakpoint gestures on automation.setPoints.
target_sources(vibe-tests PRIVATE unit/AutomationGestureTests.cpp)
# T-072: metronome and count-in
target_sources(vibe-tests PRIVATE unit/MetronomeTests.cpp)
# T-073: audio recording (AC1-AC3, AC4 engine side; AC4 notifications over RPC below).
target_sources(vibe-tests PRIVATE unit/RecordingTests.cpp)
# T-233: the locks of the recording inputs
target_sources(vibe-tests PRIVATE unit/RecordingLockTests.cpp support/NestedSharedLocks.cpp)
add_test(NAME "T-073 recording progress RPC integration (AC4)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recording.py"
                 $<TARGET_FILE:vibe-engine> -k test_ac4)
set_tests_properties("T-073 recording progress RPC integration (AC4)" PROPERTIES TIMEOUT 120)
# T-074: MIDI recording (AC1-AC3 and AC4 engine side in RecordingTests.cpp; AC4 notifications over RPC).
add_test(NAME "T-074 MIDI recording progress RPC integration (AC4)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recording.py"
                 $<TARGET_FILE:vibe-engine> -k test_midi_ac4)
set_tests_properties("T-074 MIDI recording progress RPC integration (AC4)" PROPERTIES TIMEOUT 120)
# Review finding 2: SIGTERM during a take keeps it recoverable (recovery.list / recovery.restore). The cases skip
# themselves on Windows (no SIGTERM for console processes).
add_test(NAME "T-073 SIGTERM during a recording keeps the take recoverable (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recording.py"
                 $<TARGET_FILE:vibe-engine> -k test_sigterm_during_recording)
set_tests_properties("T-073 SIGTERM during a recording keeps the take recoverable (RPC integration)"
                     PROPERTIES TIMEOUT 180)
# Re-review R2: the same with stdin EOF (--exit-on-stdin-eof, the MCP-spawned engine), on every platform.
add_test(NAME "T-073 stdin EOF during a recording keeps the take recoverable (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recording.py"
                 $<TARGET_FILE:vibe-engine> -k test_stdin_eof_during_recording)
set_tests_properties("T-073 stdin EOF during a recording keeps the take recoverable (RPC integration)"
                     PROPERTIES TIMEOUT 180)
# T-108: SIGKILL during a recording keeps the partial take (recovery.list / restore / discard).
add_test(NAME "T-108 AC1 a partial recording is offered and restored after SIGKILL (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recording.py"
                 $<TARGET_FILE:vibe-engine> -k test_t108_ac1)
set_tests_properties("T-108 AC1 a partial recording is offered and restored after SIGKILL (RPC integration)"
                     PROPERTIES TIMEOUT 240)
add_test(NAME "T-108 AC2 discarding a partial recording deletes its file, nothing before (RPC integration)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_recording.py"
                 $<TARGET_FILE:vibe-engine> -k test_t108_ac2)
set_tests_properties("T-108 AC2 discarding a partial recording deletes its file, nothing before (RPC integration)"
                     PROPERTIES TIMEOUT 240)
# T-045: replaces the global operator new/delete of vibe-tests to count audio-callback allocations.
target_sources(vibe-tests PRIVATE support/AllocationCounter.cpp)

# T-039 AC1-AC3 against a real `vibe-engine --headless` process (crash isolation, restart with --settings-dir).
# On Linux also: a scanner child stuck in a hanging plugin (VibeTestHang) does not outlive a killed engine.
set(VIBE_T039_HANG_ARGS)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(VIBE_T039_HANG_ARGS --hang-plugins "${PROJECT_BINARY_DIR}/test-plugins-hang/VST3")
endif()
add_test(NAME "T-039 plugin scan RPC integration (AC1 AC2 AC3)"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/test_plugins.py" $<TARGET_FILE:vibe-engine>
                 "${PROJECT_BINARY_DIR}/test-plugins/$<CONFIG>/VST3"
                 "${PROJECT_BINARY_DIR}/test-plugins-crash/$<CONFIG>/VST3" ${VIBE_T039_HANG_ARGS})
set_tests_properties("T-039 plugin scan RPC integration (AC1 AC2 AC3)" PROPERTIES TIMEOUT 300)

# T-043: the open-source VST3 plugin check (.github/workflows/oss-plugin.yml, weekly + manual, with Surge XT). Here the
# same scenario script runs with the repository's own VibeTestSynth so it keeps working between the weekly runs, and
# the download helper is checked offline (an asset is unpacked only when its SHA-256 equals the pin).
add_test(NAME "T-043 OSS plugin scenario script with VibeTestSynth"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rpc/oss_plugin_check.py" --engine
                 $<TARGET_FILE:vibe-engine> --plugin-dir "${PROJECT_BINARY_DIR}/test-plugins/$<CONFIG>/VST3"
                 --plugin-name VibeTestSynth)
set_tests_properties("T-043 OSS plugin scenario script with VibeTestSynth" PROPERTIES TIMEOUT 300)
add_test(NAME "T-043 AC1 pinned release asset is verified by SHA-256 before unpacking"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_fetch_release_asset.py")
set_tests_properties("T-043 AC1 pinned release asset is verified by SHA-256 before unpacking" PROPERTIES TIMEOUT 120)

# T-051: playback performance benchmark (16 MIDI tracks with synth + EQ + compressor, 2 returns with reverb/delay):
# offline render speed (AC1) and overruns during 30 s of real-time playback on the null device (AC2). Only with
# -DVIBE_BUILD_BENCHMARKS=ON (off by default, so the normal suite never runs it) and meant for a Release build:
#   cmake --preset linux-release -DVIBE_BUILD_BENCHMARKS=ON && cmake --build --preset linux-release --target vibe-benchmarks
#   ctest --preset linux-release -L benchmark --output-on-failure
# Run weekly and on manual dispatch by .github/workflows/benchmark.yml (ADR-014, ADR-021). The normal suite only checks
# that workflow's triggers (AC3, a quick text check).
add_test(NAME "T-051 AC3 benchmark workflow runs only on schedule and workflow_dispatch"
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_benchmark_workflow.py"
                 "${PROJECT_SOURCE_DIR}")
set_tests_properties("T-051 AC3 benchmark workflow runs only on schedule and workflow_dispatch" PROPERTIES TIMEOUT 60)
if(VIBE_BUILD_BENCHMARKS)
  add_executable(vibe-benchmarks benchmark/PlaybackBenchmark.cpp benchmark/MaskingBenchmark.cpp support/ProcessTempRoot.cpp
                                 support/JuceAssertionListener.cpp)
  target_include_directories(vibe-benchmarks PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(vibe-benchmarks PRIVATE vibe::engine Catch2::Catch2WithMain juce::juce_recommended_warning_flags)
  set_target_properties(vibe-benchmarks PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
  # The tests run one at a time (RUN_SERIAL): another test running at the same time would distort the timings.
  catch_discover_tests(vibe-benchmarks TEST_SPEC ${VIBE_TEST_LIST_ORDER} DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 600 LABELS benchmark RUN_SERIAL TRUE)
endif()
