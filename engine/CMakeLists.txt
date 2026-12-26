# vibe_engine_lib: all engine code (static library, linked by the executable and tests).
# vibe-engine: thin console executable around the library.

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/include/vibe/Version.h.in"
               "${CMAKE_CURRENT_BINARY_DIR}/generated/vibe/Version.h" @ONLY)

add_library(vibe_engine_lib STATIC)
add_library(vibe::engine ALIAS vibe_engine_lib)

target_sources(
  vibe_engine_lib
  PRIVATE src/EngineInfo.cpp
          src/Paths.cpp
          src/SettingsFile.cpp
          src/FolderDeleter.cpp
          src/EngineHost.cpp
          audio/NullAudioDevice.cpp
          analysis/OfflineRender.cpp
          src/BackgroundTask.cpp
          model/Project.cpp
          model/ProjectFile.cpp
          commands/CommandDispatcher.cpp
          commands/BatchReferences.cpp
          commands/CoreCommands.cpp
          commands/ProjectFileCommands.cpp
          model/TrackColours.cpp
          model/TrackCopies.cpp
          model/Tracks.cpp
          commands/TrackCommands.cpp
          model/Clips.cpp
          model/Humanize.cpp
          commands/ClipCommands.cpp
          rpc/ConnectionPolicy.cpp
          rpc/JsonRpc.cpp
          rpc/RpcServer.cpp
          rpc/WebSocketTransport.cpp)
# T-016: transport (playback, tempo, time signature, loop).
target_sources(vibe_engine_lib PRIVATE model/Transport.cpp commands/TransportCommands.cpp)
# T-193: decompression of FLAC clips before playback starts.
target_sources(vibe_engine_lib PRIVATE model/CompressedAudio.cpp)
# T-072: metronome and count-in
target_sources(vibe_engine_lib PRIVATE model/Metronome.cpp)
# T-071: track inputs, arm and monitoring
target_sources(vibe_engine_lib PRIVATE model/TrackInputs.cpp)
target_sources(vibe_engine_lib PRIVATE model/Recording.cpp) # T-073

# T-020: clip editing commands (duplicate, split, update); helpers shared by the clip commands.
target_sources(vibe_engine_lib PRIVATE model/ClipEdits.cpp commands/ClipCommandSupport.cpp
                                       commands/ClipEditCommands.cpp)

# T-017: built-in synth and device commands.
target_sources(vibe_engine_lib PRIVATE audio/BuiltinParameters.cpp audio/BuiltinSynth.cpp model/BuiltinPresets.cpp model/Devices.cpp model/DeviceParameters.cpp model/ParameterText.cpp model/DevicePresets.cpp
                                      commands/DeviceCommands.cpp)

# T-046: built-in audio effects (EQ, compressor, reverb, delay, chorus, filter).
target_sources(vibe_engine_lib PRIVATE audio/BuiltinEffects.cpp)

# T-089: offline project render command (project.render).
target_sources(vibe_engine_lib PRIVATE commands/RenderCommands.cpp)

# T-021: audio file import (content-addressed audio store, clip.importAudio). juce_cryptography for SHA-256.
target_sources(vibe_engine_lib PRIVATE model/AudioFiles.cpp commands/AudioClipCommands.cpp)
# T-022: audio clip properties (gain, fades, offset) and audio clip duplicate/split.
target_sources(vibe_engine_lib PRIVATE model/AudioClipEdits.cpp)
# T-119: clip looping (clip.setLoop).
target_sources(vibe_engine_lib PRIVATE model/ClipLoops.cpp)
# T-132: audio warp (clip.setWarp): time stretching with Rubber Band, off the audio thread. cmake/patches has the
# interface shared with the patched Tracktion graph builder.
target_sources(vibe_engine_lib PRIVATE audio/TimeStretch.cpp model/StretchedAudio.cpp model/ClipWarp.cpp)
target_include_directories(vibe_engine_lib PRIVATE "${PROJECT_SOURCE_DIR}/cmake/patches")
# Patched copy of a Tracktion header (engine/model/DeviceParameters.cpp).
target_include_directories(vibe_engine_lib PRIVATE "${CMAKE_BINARY_DIR}/_vibe_patched")
target_link_libraries(vibe_engine_lib PRIVATE vibe::rubberband)
# T-133: tempo and beats of audio files (analysis.detectTempo, default of clip.setWarp), found on a worker thread.
target_sources(vibe_engine_lib PRIVATE analysis/OnsetEnvelope.cpp analysis/TempoDetection.cpp model/TempoDetections.cpp)
# T-047: mixer channel (track fader plugin, volume/pan/mute/solo commands).
target_sources(vibe_engine_lib PRIVATE audio/TrackFader.cpp audio/AutomationState.cpp model/Mixer.cpp commands/MixerCommands.cpp)
# T-049: master channel (volume, pan, device chain).
target_sources(vibe_engine_lib PRIVATE model/Master.cpp model/LiveChanges.cpp commands/Gestures.cpp commands/Previews.cpp)
target_sources(vibe_engine_lib PRIVATE commands/BackgroundJobs.cpp) # T-213
# T-048: return tracks and sends (send.add, send.setLevel, send.remove).
target_sources(vibe_engine_lib PRIVATE model/Sends.cpp commands/SendCommands.cpp)
# T-050: level metering (track/master meters, mixer.getMeters, mixer.meters notification).
target_sources(vibe_engine_lib PRIVATE audio/LevelMeter.cpp model/Meters.cpp)
# T-125: live notes on a track's instrument (track.noteOn, track.noteOff, track.playNote).
target_sources(vibe_engine_lib PRIVATE audio/LiveNoteInput.cpp model/LiveNotes.cpp commands/LiveNoteCommands.cpp)
# T-136: sidechains (device.setSidechain).
target_sources(vibe_engine_lib PRIVATE audio/Sidechain.cpp model/Sidechain.cpp)
# T-137: layers of an instrument (racks, plugin outputs): signal path.
target_sources(vibe_engine_lib PRIVATE audio/InstrumentLayers.cpp)
# T-127: live device and track data for the graphical panels (live.watch, live.data).
target_sources(vibe_engine_lib PRIVATE audio/SignalTap.cpp analysis/LiveSpectrum.cpp model/LiveWatches.cpp
                                       commands/LiveWatchCommands.cpp)
# T-023: waveform peaks (clip.getPeaks) from an in-memory per-file peak cache.
target_sources(vibe_engine_lib PRIVATE model/AudioPeaks.cpp)
target_link_libraries(vibe_engine_lib PRIVATE juce::juce_cryptography)
# T-039: plugin scanning (scanner child processes) and the plugin catalogue (plugins.scan, plugins.list).
target_sources(vibe_engine_lib PRIVATE plugins/PluginScanner.cpp plugins/PluginCatalogue.cpp
                                       commands/PluginCommands.cpp)

# T-045: built-in Sampler (Vibe BuiltinSamplerPlugin) and its commands (sampler.*).
target_sources(vibe_engine_lib PRIVATE audio/BuiltinSampler.cpp model/Sampler.cpp commands/SamplerCommands.cpp)

# T-144: built-in drum synth and drumSynth.getWaveform.
target_sources(vibe_engine_lib PRIVATE audio/DrumVoices.cpp audio/BuiltinDrumSynth.cpp commands/DrumSynthCommands.cpp)

# T-148: the user's sample folders and the index of their files (samples.*).
target_sources(vibe_engine_lib PRIVATE samples/SampleLibrary.cpp samples/FoldCase.cpp commands/SampleCommands.cpp)

# T-149: sample preview at the output and analysis of files outside the project.
target_sources(vibe_engine_lib PRIVATE audio/PreviewMixer.cpp samples/SampleReading.cpp samples/PreviewPlayer.cpp
                                       analysis/PitchDetection.cpp commands/SampleFileSupport.cpp commands/FileReads.cpp)

# T-099: app.getMcpInfo (engine URL and MCP server location for the "Connect AI" dialog).
target_sources(vibe_engine_lib PRIVATE src/McpInfo.cpp commands/AppCommands.cpp)
# T-044: plugin editor windows (device.openEditor/closeEditor; the windows themselves are made by the desktop app).
target_sources(vibe_engine_lib PRIVATE model/PluginEditors.cpp commands/PluginEditorCommands.cpp)

# T-077: automation (Tracktion automation curves on volume, pan, send levels and device parameters).
target_sources(vibe_engine_lib PRIVATE model/Automation.cpp commands/AutomationCommands.cpp)

# T-079: project versions (version.save, version.list, version.switch).
target_sources(vibe_engine_lib PRIVATE versioning/ProjectVersions.cpp commands/VersionCommands.cpp)
# T-081: version.diff (differences between two project states).
target_sources(vibe_engine_lib PRIVATE versioning/VersionDiff.cpp)
# T-086: autosave and crash recovery
target_sources(vibe_engine_lib PRIVATE recovery/Autosave.cpp commands/RecoveryCommands.cpp)

# T-069: test audio and MIDI input devices (`vibe-engine --test-devices`) and the test.* commands.
target_sources(vibe_engine_lib PRIVATE audio/TestAudioInput.cpp audio/TestDevices.cpp commands/TestDeviceCommands.cpp)
# T-190: transport buttons of MIDI keyboards.
target_sources(vibe_engine_lib PRIVATE audio/TransportButtons.cpp audio/MidiControllers.cpp commands/TransportButtonCommands.cpp)
target_sources(vibe_engine_lib PRIVATE audio/PlaybackBrake.cpp) # T-207
# T-070: audio and MIDI device settings commands.
target_sources(vibe_engine_lib PRIVATE audio/AudioDeviceSettings.cpp commands/AudioDeviceCommands.cpp)

# T-060: loudness and level statistics (analysis "ears", pure DSP on buffers).
target_sources(vibe_engine_lib PRIVATE analysis/LevelStats.cpp)
# T-061: spectral band analysis (average spectrum, band energies, centroid, rolloff).
target_sources(vibe_engine_lib PRIVATE analysis/SpectrumStats.cpp)
# T-059: analysis render targets (a track, a set of tracks or the master into memory, on a copy of the Edit).
target_sources(vibe_engine_lib PRIVATE analysis/AnalysisRender.cpp)
# T-062: spectrogram PNG (STFT, log-frequency axis, magma colour map, built-in bitmap font; headless).
target_sources(vibe_engine_lib PRIVATE analysis/Spectrogram.cpp analysis/SpectrogramFft.cpp analysis/MagmaColourMap.cpp)
# T-063: analysis.analyze (loudness, bands and spectrogram of the master or tracks; engine-owned output folder).
target_sources(vibe_engine_lib PRIVATE analysis/AnalysisOutputs.cpp commands/AnalysisCommands.cpp)
# T-064: rule-based text description of the analysis results.
target_sources(vibe_engine_lib PRIVATE analysis/AnalysisDescription.cpp)
# T-150: analysis.masking (which tracks hide each other, in which band and bars).
target_sources(vibe_engine_lib PRIVATE analysis/Masking.cpp analysis/MaskingRender.cpp commands/MaskingCommand.cpp)
# T-065: analysis.audition (a plugin or preset alone in a temporary edit); device helpers shared with it.
target_sources(vibe_engine_lib PRIVATE analysis/Audition.cpp commands/DeviceCommandSupport.cpp)
# T-145: the drum synth's kits and their description in analysis.audition.
target_sources(vibe_engine_lib PRIVATE model/DrumSynthKits.cpp analysis/DrumKitDescription.cpp)
# T-083: export.audio (WAV export: bit depth, effect tail, normalize, TPDF dither).
target_sources(vibe_engine_lib PRIVATE analysis/AudioExport.cpp)

target_include_directories(
  vibe_engine_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
                         "${CMAKE_CURRENT_BINARY_DIR}/generated")

target_compile_features(vibe_engine_lib PUBLIC cxx_std_20)

# JUCE modules are INTERFACE libraries whose sources are compiled into the consumer.
# They are compiled once, into this static library; their compile definitions and include
# directories are re-exported so the executable and tests see the same configuration.
target_link_libraries(
  vibe_engine_lib
  PRIVATE tracktion::tracktion_core
          tracktion::tracktion_graph
          tracktion::tracktion_engine
          juce::juce_audio_devices
          juce::juce_audio_formats
          juce::juce_audio_processors
          juce::juce_audio_utils
          juce::juce_dsp
          juce::juce_osc
          ixwebsocket::ixwebsocket
  PUBLIC juce::juce_recommended_config_flags vibe::schema
         # T-092: libmp3lame (LGPL) as a separate shared library, linked dynamically (docs/THIRD_PARTY.md). PUBLIC so
         # the tests can call the LAME API directly; executables get it as a shared-library dependency.
         vibe::mp3lame)

# JUCE's WebBrowserComponent only when the desktop app is built (VIBE_BUILD_APP): JUCE modules are
# compiled once, into this library, so the app and the engine share one configuration.
if(VIBE_BUILD_APP)
  set(_vibe_web_browser_definitions JUCE_WEB_BROWSER=1)
  if(WIN32)
    list(APPEND _vibe_web_browser_definitions JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
  endif()
else()
  set(_vibe_web_browser_definitions JUCE_WEB_BROWSER=0)
endif()

# T-117: JUCE's ASIO device type (Windows only). juce_audio_devices.cpp includes <iasiodrv.h>, found in
# third_party/asiosdk/include (a Vibe wrapper around the unmodified SDK headers in third_party/asiosdk/common).
if(WIN32)
  set(_vibe_juce_asio 1)
  target_include_directories(vibe_engine_lib PRIVATE "${PROJECT_SOURCE_DIR}/third_party/asiosdk/include")
else()
  set(_vibe_juce_asio 0)
endif()

target_compile_definitions(
  vibe_engine_lib
  PUBLIC JUCE_DISABLE_JUCE_VERSION_PRINTING=1
         ${_vibe_web_browser_definitions}
         JUCE_USE_CURL=0
         JUCE_STRICT_REFCOUNTEDPOINTER=1
         JUCE_MODAL_LOOPS_PERMITTED=1
         JUCE_PLUGINHOST_VST3=1
         JUCE_PLUGINHOST_AU=1
         JUCE_PLUGINHOST_LADSPA=0
         JUCE_JACK=0
         # System audio device types offered to the desktop app (T-091, AudioDeviceMode::system): WASAPI
         # (shared mode is the default type) on Windows, CoreAudio on macOS (always on), ALSA on Linux.
         # DirectSound is off: WASAPI covers Windows output. T-117: ASIO on Windows only, built against the
         # vendored Steinberg ASIO SDK headers (GPLv3 option; third_party/asiosdk, docs/THIRD_PARTY.md).
         JUCE_WASAPI=1
         JUCE_DIRECTSOUND=0
         JUCE_ASIO=${_vibe_juce_asio}
         JUCE_ALSA=1
         # T-092: JUCE's MP3 reader (decoder only; MP3 patents have expired, ADR-021) so MP3 files written through
         # libmp3lame can be decoded and checked. Clip import stays WAV/AIFF/FLAC (model/AudioFiles.cpp).
         JUCE_USE_MP3AUDIOFORMAT=1
         TRACKTION_ENABLE_TIMESTRETCH_SOUNDTOUCH=1
         TRACKTION_LOG_DEVICES=0
         # Debug: route jassert failures through juce::Logger so the test binary can turn them
         # into test failures (tests/support/JuceAssertionListener.cpp). Release keeps jassert a no-op.
         $<$<CONFIG:Debug>:JUCE_LOG_ASSERTIONS=1>)

target_compile_definitions(
  vibe_engine_lib INTERFACE $<TARGET_PROPERTY:vibe_engine_lib,COMPILE_DEFINITIONS>)
target_include_directories(
  vibe_engine_lib INTERFACE $<TARGET_PROPERTY:vibe_engine_lib,INCLUDE_DIRECTORIES>)

# T-103: OBJC/OBJCXX too: on macOS the JUCE and Tracktion modules compile as Objective-C++ (.mm), and exported weak
# definitions in the host are coalesced by dyld with those of a loaded plugin that exports its own JUCE code.
set_target_properties(vibe_engine_lib PROPERTIES POSITION_INDEPENDENT_CODE ON
                                                 C_VISIBILITY_PRESET hidden
                                                 CXX_VISIBILITY_PRESET hidden
                                                 OBJC_VISIBILITY_PRESET hidden
                                                 OBJCXX_VISIBILITY_PRESET hidden)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
  target_compile_options(vibe_engine_lib PRIVATE -Wno-unknown-pragmas)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(vibe_engine_lib PUBLIC atomic)
endif()

if(APPLE)
  target_compile_options(vibe_engine_lib PRIVATE -fno-aligned-allocation)
endif()

# WebView headers/libraries for JUCE's WebBrowserComponent (compiled into this library, used by app/).
if(VIBE_BUILD_APP)
  if(WIN32)
    # WebView2 SDK headers + WebView2LoaderStatic.lib (cmake/Dependencies.cmake).
    target_link_libraries(vibe_engine_lib PRIVATE juce::juce_webview2)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # WebKitGTK + GTK 3 headers only; JUCE loads the libraries at run time.
    target_link_libraries(vibe_engine_lib PRIVATE juce::pkgconfig_JUCE_BROWSER_LINUX_DEPS)
  endif()
endif()

# Console executable.
juce_add_console_app(vibe-engine PRODUCT_NAME "vibe-engine")
target_sources(vibe-engine PRIVATE src/main.cpp)
target_link_libraries(vibe-engine PRIVATE vibe::engine juce::juce_recommended_warning_flags)
# Single-config: <build>/bin/vibe-engine; multi-config (Visual Studio): <build>/bin/<Config>/vibe-engine.exe
set_target_properties(vibe-engine PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")

# T-001 AC2: `vibe-engine --version` prints a semantic version and exits 0.
add_test(NAME "T-001 AC2 vibe-engine --version prints semver"
         COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:vibe-engine>
                 -DEXPECTED_VERSION=${PROJECT_VERSION} -P
                 "${PROJECT_SOURCE_DIR}/cmake/tests/CheckVersion.cmake")
