#pragma once

#include "vibe/model/PluginEditors.h"

#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vibe
{
class FolderDeleter;
namespace audio
{
class AudioDeviceSettings;
class DeviceTaps;
class LevelMeter;
class LiveNoteInputs;
class MidiControllers;
class NullRealtimeAudioIODevice;
class PlaybackBrake;
class SignalTap;
class TestDevices;
} // namespace audio
namespace model
{
class StretchedAudioCache;
} // namespace model

/** Which audio device the EngineHost opens. */
enum class AudioDeviceMode
{
    /** No device at all (default; offline rendering and command tests). Nothing plays in real time. */
    none,
    /** The real-time null device (vibe::audio::NullRealtimeAudioIODevice): no hardware, output discarded,
        transport runs at real-time rate. Used by `vibe-engine --headless` and playback tests. */
    nullRealtime,
    /** The system's default audio output (desktop app, T-091): WASAPI shared mode ("Windows Audio") on Windows,
        CoreAudio on macOS, ALSA on Linux; no inputs. If it cannot be opened the host falls back to the real-time
        null device and reports why in EngineHost::audioDeviceFallbackReason(). Only this mode registers the
        system audio device types; the other modes never touch audio hardware. */
    system,
    /** T-069 test devices (`vibe-engine --headless --test-devices`, tests): registers the real-time null device type
        and the test device type "Vibe Test" (vibe/audio/NullAudioDevice.h: the null device's pacing plus two input
        channels that play EngineHostOptions::testAudioInputFile in a loop), opens the test device with both inputs
        and adds the virtual MIDI input "Vibe Test MIDI In" (vibe/audio/TestDevices.h) whose events tests inject.
        Never registers system devices. Only this mode creates the test devices; every other mode removes the
        virtual MIDI input from the engine settings (a leftover of an earlier test-device run). */
    test,
};

/** The master output meter (T-050) of an engine created by an EngineHost: post master volume and fades, live
    playback only. nullptr for an engine not created by EngineHost. Any thread. */
[[nodiscard]] const audio::LevelMeter* masterOutputMeter (tracktion::Engine& engine) noexcept;

/** T-070: the audio device selection (audio.setDevice / audio.getDevices) of an engine created by an EngineHost that
    opened a device manager (every mode except AudioDeviceMode::none); nullptr otherwise. Message thread. */
[[nodiscard]] audio::AudioDeviceSettings* audioDeviceSettings (tracktion::Engine& engine) noexcept;

/** T-125: the live notes of the open projects' tracks of an engine created by an EngineHost; nullptr otherwise. Message
    thread. */
[[nodiscard]] audio::LiveNoteInputs* liveNoteInputs (tracktion::Engine& engine) noexcept;

/** T-125: called by Tracktion's playback graph builder (patched, cmake/Dependencies.cmake) for every audio track of a
    live graph (not offline renders), with the node in front of the track's plugins. Adds the live note node
    (audio::makeLiveNoteNode) if the track has an instrument and belongs to an open project. `trackPlays` as there.
    Message thread. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node> insertLiveNoteNode (tracktion::AudioTrack& track,
                                                                          std::unique_ptr<tracktion::graph::Node> node,
                                                                          std::function<bool()> trackPlays);

/** T-127: the signal taps of the open projects' devices of an engine created by an EngineHost; nullptr otherwise.
    Message thread. */
[[nodiscard]] audio::DeviceTaps* deviceTaps (tracktion::Engine& engine) noexcept;

/** T-127: the master output's signal, at the place of masterOutputMeter(); nullptr for an engine not created by
    EngineHost. */
[[nodiscard]] std::shared_ptr<audio::SignalTap> masterSignalTap (tracktion::Engine& engine) noexcept;

/** T-127: called by Tracktion's playback graph builder (patched, cmake/Dependencies.cmake) in live graphs (not offline
    renders) for the node of a plugin: the tap it hands its input and output to (audio::captureTapInput and
    captureTapOutput), or nullptr if the plugin is not a device of an open project. Message thread. */
[[nodiscard]] std::shared_ptr<audio::SignalTap> deviceSignalTap (tracktion::Plugin& plugin);
/** T-127: likewise, for a plugin in a plugin list that gets no node (e.g. a hosted one that is still loading): adds one
    that captures the signal the device passes on, if it is a device of an open project. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node>
tapUnprocessedDevice (tracktion::Plugin& plugin, std::unique_ptr<tracktion::graph::Node> node);

/** T-190: the transport buttons of MIDI keyboards of an engine created by an EngineHost that opened a device manager
    (every mode except AudioDeviceMode::none); nullptr otherwise. Message thread. */
[[nodiscard]] audio::MidiControllers* midiControllers (tracktion::Engine& engine) noexcept;

/** T-207: what stops the play head of an engine created by an EngineHost while the message thread is busy
    (vibe/audio/PlaybackBrake.h); nullptr otherwise. Any thread. */
[[nodiscard]] std::shared_ptr<audio::PlaybackBrake> playbackBrake (tracktion::Engine& engine) noexcept;
/** T-207: called by the patched EditPlaybackContext (cmake/Dependencies.cmake) on the audio thread, at the start of
    each block: whether to stop the play head now. */
[[nodiscard]] bool shouldBrakePlayHead (tracktion::Engine& engine, bool playHeadRuns) noexcept;

/** T-213: whether a stop holds the play head that did not run yet. Called by the patched TransportControl.
    Any thread. */
[[nodiscard]] bool isPlayHeadBraked (tracktion::Engine& engine) noexcept;

/** T-132: the stretched copies of audio files that warped clips play (vibe/model/StretchedAudio.h), of an engine
   created by an EngineHost; nullptr otherwise. Message thread. */
[[nodiscard]] model::StretchedAudioCache* stretchedAudioCache (tracktion::Engine& engine) noexcept;

/** T-215: what deletes the folders of closed projects in the background, of an engine created by an EngineHost; nullptr
    otherwise. Message thread. */
[[nodiscard]] FolderDeleter* folderDeleter (tracktion::Engine& engine) noexcept;

/** Name of the system device type AudioDeviceMode::system opens on this platform ("Windows Audio",
    "CoreAudio" or "ALSA"). */
[[nodiscard]] const char* defaultSystemAudioDeviceType() noexcept;

/** Options for constructing an EngineHost. */
struct EngineHostOptions
{
    /** Application name; also the name of the default settings folder. */
    std::string applicationName = "VibeDAW";

    /** Folder for Tracktion's settings and caches. If empty, the platform default is used
        (e.g. ~/.config/<applicationName> on Linux). Tests pass a temporary folder here. */
    juce::File settingsDirectory;

    /** Audio device to open at construction. */
    AudioDeviceMode audioDevice = AudioDeviceMode::none;
    /** Sample rate and buffer size for AudioDeviceMode::nullRealtime, AudioDeviceMode::test and the null fallback of
        AudioDeviceMode::system (a system device uses its own defaults), unless a stored choice applies (below).

        T-070 stored choice: if the settings hold an audio.setDevice choice (audio::AudioDeviceSettings) of a type
        this mode offers, the host opens it instead of the default device: nullRealtime accepts "Vibe Null", test
        accepts "Vibe Test" and "Vibe Null", system accepts any registered type. If it does not open, the default
        device of the mode is opened as before. A stored "Vibe Test" choice is discarded by every mode but test. */
    double sampleRate = 48000.0;
    int bufferSize = 256;
    /** AudioDeviceMode::system: the device type to open; empty = defaultSystemAudioDeviceType(). Tests set an
        unknown type to exercise the fallback. */
    std::string systemDeviceType;
    /** AudioDeviceMode::test: the WAV (or AIFF/FLAC) file the test audio input plays, read completely at start-up;
        empty = silent inputs. If it cannot be read, audioDeviceError() says why and no device is opened. */
    juce::File testAudioInputFile;
    /** AudioDeviceMode::test, T-073 test hook: the input and output latency in samples the test audio device reports
        and simulates (audio::SimulatedLatency). */
    int testInputLatencySamples = 0;
    int testOutputLatencySamples = 0;
    /** AudioDeviceMode::test, T-116 test hook: the test audio device's audio thread wakes only on multiples of this
        many microseconds (audio::SimulatedWakeGranularity; 15625 emulates Windows' default timer); 0 = off. */
    int testDeviceWakeGranularityMicroseconds = 0;

    /** AudioDeviceMode::test, T-190: names of further virtual MIDI inputs (audio::TestMidiInput), e.g. the control port
        of a keyboard. */
    std::vector<std::string> testMidiPorts;

    /** T-044: makes the engine's UIBehaviour for a host that can show plugin editor windows (the desktop app;
        vibe/model/PluginEditors.h). Empty (default, headless): Tracktion's default UIBehaviour, which shows nothing,
        and device.openEditor fails with not_supported. */
    std::function<std::unique_ptr<model::PluginEditorHost>()> pluginEditorHost;
};

/**
    Owns the tracktion::Engine for the lifetime of the process (or of a test).

    Headless behaviour (every mode except AudioDeviceMode::system): no system audio device type is registered,
    so no system audio device is ever opened, and no UI is shown, so the engine works on machines without an
    audio device or display (CI, tests). Offline rendering (vibe::renderToWav) works
    without a device. With AudioDeviceMode::nullRealtime the host registers the real-time null device type
    with Tracktion's DeviceManager and opens it (T-090), so TransportControl plays in real time.
    Tracktion finishes parts of the set-up asynchronously on the message thread (DeviceManager::prepareToStart
    after the device starts, and a MIDI device rescan after tracks are created that reallocates playback
    contexts and stops a transport started before it), so let the message loop run before starting playback
    on a raw TransportControl; the transport.* commands use model::PlaybackController, which restarts such a
    transport. A beat is always a quarter note (EngineBehaviour::lengthOfOneBeatDependsOnTimeSignature() is
    false), whatever the time signature.

    Requirements: JUCE must be initialised (juce::ScopedJuceInitialiser_GUI) and the host must be
    created, used and destroyed on the JUCE message thread. Edits created from engine() must be
    destroyed before the host.
*/
class EngineHost final
{
public:
    explicit EngineHost (EngineHostOptions options = {});
    ~EngineHost();

    EngineHost (const EngineHost&) = delete;
    EngineHost& operator= (const EngineHost&) = delete;

    [[nodiscard]] tracktion::Engine& engine() noexcept { return *trackEngine; }

    /** True when the engine never opens a system audio device (every mode except AudioDeviceMode::system). */
    [[nodiscard]] bool isHeadless() const noexcept { return headless; }

    /** The kind of device opened at start-up (set once, in the constructor): AudioDeviceMode::system for a
        system device, nullRealtime for the null device (also after a system-device fallback), test for the test
        device, none if no device was opened. It is not updated afterwards: neither when the device later
        disappears (e.g. headphones unplugged) nor when audio.setDevice opens another device (T-070); query the
        AudioDeviceManager (or AudioDeviceSettings::current()) for the current device. */
    [[nodiscard]] AudioDeviceMode audioDeviceMode() const noexcept { return deviceMode; }

    /** Why no audio device could be opened at all (for AudioDeviceMode::system: not even the null fallback);
        empty on success. */
    [[nodiscard]] const std::string& audioDeviceError() const noexcept { return deviceError; }

    /** AudioDeviceMode::system only: why the system output could not be opened, so the host fell back to the
        null device; empty if the system output is open. */
    [[nodiscard]] const std::string& audioDeviceFallbackReason() const noexcept { return fallbackReason; }

    /** T-070: why the stored audio device choice (audio.setDevice) could not be opened at start-up, so the host
        opened its mode's default device instead (the choice stays stored for a later start); empty if no choice
        was stored, it was not used in this mode, or it opened. */
    [[nodiscard]] const std::string& audioDeviceRestoreError() const noexcept { return storedDeviceError; }

    /** AudioDeviceMode::test: the test devices (input signal, stream clock, virtual MIDI input); nullptr in every
        other mode or if the test audio input file could not be read. */
    [[nodiscard]] audio::TestDevices* testDevices() noexcept { return testDeviceSet.get(); }

    /** T-070: the audio device selection; nullptr in AudioDeviceMode::none (see vibe::audioDeviceSettings). */
    [[nodiscard]] audio::AudioDeviceSettings* deviceSettings() noexcept { return deviceSelection.get(); }

    /** The open real-time null device (its overrun/callback counters are for T-051), or nullptr if none is
        open. Call on the message thread. */
    [[nodiscard]] audio::NullRealtimeAudioIODevice* nullAudioDevice() noexcept;

    /** Stops the worker threads of the engine's background job pool (tracktion::BackgroundJobManager) and waits
        for them to exit, so that destroying the engine does not have to. Running jobs are stopped and pending
        ones deleted first, as tracktion::Engine's destructor does; no background job runs afterwards, so call
        it only when the engine is about to be destroyed (the destructor does) and after every Edit of the
        engine has been destroyed. Call on the message thread. Returns the number of pool threads stopped by
        this call (0 if they were already stopped). If a job ignores the stop request for
        `timeoutMilliseconds`, it gives up and leaves the remaining threads to the engine's destructor.

        Why: juce::ThreadPool's destructor gives each of its threads only 500 ms to exit after asking it to and
        otherwise kills it (jassertfalse in juce_Thread.cpp). On a busy machine an idle pool thread can wait
        longer than that to be scheduled (Windows CI), which aborted tests while their engine was destroyed. */
    int stopBackgroundJobThreads (int timeoutMilliseconds = 30000);

    /** Stops the thread of the engine's audio thumbnail cache (JUCE's "thumb cache" juce::TimeSliceThread, owned
        by tracktion::AudioFileManager) and waits up to `timeoutMilliseconds` for it to exit, so that destroying
        the engine does not have to. No thumbnail is built afterwards, so call it only when the engine is about to
        be destroyed (the destructor does). Call on the message thread. Returns true if the thread is not running
        (any more); false if it did not exit in time, which leaves it to the engine's destructor.

        Why (T-097): ~TimeSliceThread gives the thread only 2000 ms to exit and otherwise kills it (jassertfalse in
        juce_Thread.cpp). The thread runs at low priority in every engine; on a loaded Windows CI runner it can
        wait longer than that to be scheduled, which aborted tests while their engine was destroyed. */
    bool stopThumbnailCacheThread (int timeoutMilliseconds = 30000);

    /** Stops Tracktion's two audio file reader threads, "Preview Buffer" (AudioFileCache's background reader, low
        priority) and "Audio file decompressing" (BufferedAudioFileManager, normal priority), and waits up to
        `timeoutMilliseconds` in total for them to exit, so that destroying the engine does not have to. Both start
        when a clip whose file is not WAV/AIFF (FLAC) plays or renders. Nothing is read through them afterwards, so
        call it only when the engine is about to be destroyed (the destructor does) and after every Edit of the
        engine has been destroyed. Call on the message thread. Returns true if neither thread is running (any more);
        false if one did not exit in time, which leaves it to the engine's destructor.

        Why (T-098): as the thumbnail cache thread (T-097), ~TimeSliceThread gives each only 2000 ms to exit and
        otherwise kills it (jassertfalse in juce_Thread.cpp). */
    bool stopAudioFileReaderThreads (int timeoutMilliseconds = 30000);

    /** Tracktion's private "Preview Buffer" thread (tracktion::AudioFileCache; T-098, for tests and shutdown). */
    [[nodiscard]] juce::TimeSliceThread& previewBufferThread() noexcept;
    /** Tracktion's private "Audio file decompressing" thread (tracktion::BufferedAudioFileManager, which this creates
        if it does not exist yet; T-098, for tests and shutdown). Call on the message thread. */
    [[nodiscard]] juce::TimeSliceThread& audioFileDecompressingThread();

private:
    void openSystemDevice (const EngineHostOptions& options);
    /** Registers the null device type (and the test device type when test devices exist) and initialises
        Tracktion's DeviceManager (0 inputs or, with test devices, 2; 2 outputs). */
    void initialiseDeviceManager();
    /** Opens the null device that initialiseDeviceManager() registered; sets deviceMode or deviceError. */
    void openNullDevice (double sampleRate, int bufferSize);
    /** Opens a device of one of the real-time types initialiseDeviceManager() registered ("Vibe Null" or
        "Vibe Test", with all its inputs); sets deviceMode (to `mode`) or deviceError. */
    void openRealtimeDevice (const char* typeName, const char* deviceName, int numInputs, double sampleRate,
                             int bufferSize, AudioDeviceMode mode);
    /** T-070: opens the stored audio.setDevice choice if its type is one of `acceptedTypes` (empty = any registered
        type); returns true if it is open (deviceMode set). */
    bool openStoredDevice (const juce::StringArray& acceptedTypes);
    /** Opens the default output of the given system device type; returns the reason on failure. */
    [[nodiscard]] std::string openDefaultSystemOutput (const juce::String& typeName);

    std::unique_ptr<FolderDeleter> deleter; // T-215; destroyed last: waits until it is done
    std::unique_ptr<tracktion::Engine> trackEngine;
    std::unique_ptr<audio::TestDevices> testDeviceSet;           // T-069, AudioDeviceMode::test only
    std::unique_ptr<audio::AudioDeviceSettings> deviceSelection; // T-070, every mode but none
    std::unique_ptr<model::StretchedAudioCache> stretchedAudio;  // T-132
    std::unique_ptr<audio::MidiControllers> controllers;         // T-190, every mode but none
    bool headless = true;
    AudioDeviceMode deviceMode = AudioDeviceMode::none;
    std::string deviceError;
    std::string fallbackReason;
    std::string storedDeviceError;
    bool backgroundJobThreadsStopped = false;
};
} // namespace vibe
