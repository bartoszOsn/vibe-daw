#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <memory>
#include <string>

namespace vibe
{
namespace audio
{
class NullRealtimeAudioIODevice;
}

/** Which audio device the EngineHost opens. */
enum class AudioDeviceMode
{
    /** No device at all (default; offline rendering and command tests). Nothing plays in real time. */
    none,
    /** The real-time null device (vibe::audio::NullRealtimeAudioIODevice): no hardware, output discarded,
        transport runs at real-time rate. Used by `vibe-engine --headless` and playback tests. */
    nullRealtime,
};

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
    /** Sample rate and buffer size for AudioDeviceMode::nullRealtime. */
    double sampleRate = 48000.0;
    int bufferSize = 256;
};

/**
    Owns the tracktion::Engine for the lifetime of the process (or of a test).

    Headless behaviour: no system audio device is ever opened and no UI is shown, so the engine works on
    machines without an audio device or display (CI, tests). Offline rendering (vibe::renderToWav) works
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

    /** True when the engine never opens a system audio device. Always true for now. */
    [[nodiscard]] bool isHeadless() const noexcept { return true; }

    [[nodiscard]] AudioDeviceMode audioDeviceMode() const noexcept { return deviceMode; }

    /** Why the requested audio device could not be opened; empty on success. */
    [[nodiscard]] const std::string& audioDeviceError() const noexcept { return deviceError; }

    /** The open real-time null device (its overrun/callback counters are for T-051), or nullptr if none is
        open. Call on the message thread. */
    [[nodiscard]] audio::NullRealtimeAudioIODevice* nullAudioDevice() noexcept;

private:
    void openNullRealtimeDevice (double sampleRate, int bufferSize);

    std::unique_ptr<tracktion::Engine> trackEngine;
    AudioDeviceMode deviceMode = AudioDeviceMode::none;
    std::string deviceError;
};
} // namespace vibe
