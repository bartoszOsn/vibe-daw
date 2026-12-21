#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <variant>

namespace vibe::audio
{
/** Key of the user's audio device choice (audio.setDevice, T-070) in the engine's Tracktion settings file
    (Settings.xml in the engine settings folder). Written only by an explicit choice, never by a fallback, so a
    device the engine opened on its own (e.g. the null device after the system output failed) is not remembered. */
inline constexpr const char* audioDeviceSettingKey = "vibeAudioDevice";

/** A complete audio device choice. */
struct AudioDeviceSelection
{
    juce::String type;
    juce::String outputDevice;
    /** Empty: no input device. */
    juce::String inputDevice;
    /** 0: the device's default. */
    double sampleRate = 0.0;
    /** 0: the device's default. */
    int bufferSize = 0;

    bool operator== (const AudioDeviceSelection&) const = default;
};

/** What a device offers: from the open device, or from a probe instance that is created but never opened. */
struct AudioDeviceCapabilities
{
    int numInputs = 0;
    int numOutputs = 0;
    juce::Array<double> sampleRates;
    juce::Array<int> bufferSizes;
    int defaultBufferSize = 0;
};

/** audio.setDevice params: what to change; absent fields keep (or derive) their value. */
struct AudioDeviceRequest
{
    std::optional<juce::String> type;
    std::optional<juce::String> outputDevice;
    std::optional<juce::String> inputDevice;
    std::optional<double> sampleRate;
    std::optional<int> bufferSize;
};

/** Why audio.setDevice failed. */
struct AudioDeviceError
{
    enum class Kind
    {
        /** The request names something that does not exist or is not supported (nothing changed). */
        invalidParams,
        /** The engine has no audio devices, or the device did not open (the previous device was reopened, or the
            null device opened if that failed too). */
        notSupported,
    };

    Kind kind = Kind::invalidParams;
    std::string message;
    /** Error data: {path, supported} for invalidParams, {reason} for notSupported. */
    nlohmann::json data;
};

/**
    Audio device selection of an engine created by vibe::EngineHost (T-070): opens a device of one of the types
    registered with Tracktion's juce::AudioDeviceManager, validates a request against what the device supports, and
    stores the user's choice in the engine settings so the next engine start opens it again (EngineHost applies the
    stored choice at start-up; see EngineHost.h).

    The test device type "Vibe Test" is registered only with `--test-devices` (AudioDeviceMode::test), so it can only
    be chosen there; a stored "Vibe Test" choice is discarded by an engine without test devices
    (discardStoredTestDeviceSetup in TestDevices.h), and store() refuses it without test devices.

    Message thread only.
*/
class AudioDeviceSettings final
{
public:
    AudioDeviceSettings (tracktion::Engine& engine, bool testDevicesAvailable);

    AudioDeviceSettings (const AudioDeviceSettings&) = delete;
    AudioDeviceSettings& operator= (const AudioDeviceSettings&) = delete;

    /** The open device as a selection (actual sample rate and buffer size), or nothing if no device is open. */
    [[nodiscard]] std::optional<AudioDeviceSelection> current() const;

    /** audio.setDevice: resolves `request` against the current device (see the schema description), validates it
        (invalidParams: nothing changes), opens the device and stores the choice. If the device does not open, the
        previous device is opened again; if that fails too, the null device ("Vibe Null", not stored) is opened so
        the engine keeps a running device; with no previous device none is left open. Then notSupported is
        returned (its message says which device is open). Returns nothing on success. */
    [[nodiscard]] std::optional<AudioDeviceError> select (const AudioDeviceRequest& request);

    /** Opens exactly `selection` (all inputs of its input device, the first two outputs) and checks that the device
        runs with it (type, sample rate and buffer size when given). Returns an error message, empty on success. On
        failure the device state is unspecified (the caller restores or falls back). Does not store anything. */
    [[nodiscard]] std::string open (const AudioDeviceSelection& selection);
    /** open() with the capabilities of the device `selection` names, already probed by the caller (so the device
        is not probed twice). */
    [[nodiscard]] std::string open (const AudioDeviceSelection& selection, const AudioDeviceCapabilities& caps);

    /** The stored choice, or nothing (none stored, or unreadable). */
    [[nodiscard]] std::optional<AudioDeviceSelection> stored() const;

    /** Stores `selection` as the user's choice and flushes the settings file. A "Vibe Test" selection is ignored
        without test devices. */
    void store (const AudioDeviceSelection& selection);

    [[nodiscard]] bool hasDeviceTypes() const;

private:
    /** After open() of a new device failed: reopens `previous`, else the null device, else closes the device.
        Returns what happened (appended to the error message). */
    [[nodiscard]] std::string recoverFromFailedOpen (const std::optional<AudioDeviceSelection>& previous);
    [[nodiscard]] juce::AudioIODeviceType* findType (const juce::String& name) const;
    /** The capabilities of the device `selection` names (the open device if it is that one, otherwise a probe), or
        an error message. */
    [[nodiscard]] std::variant<AudioDeviceCapabilities, std::string>
    capabilities (const AudioDeviceSelection& selection);

    tracktion::Engine& engine;
    const bool testDevices;
};
} // namespace vibe::audio
