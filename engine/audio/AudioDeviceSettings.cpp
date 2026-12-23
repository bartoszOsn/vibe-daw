#include "vibe/audio/AudioDeviceSettings.h"

#include "vibe/audio/NullAudioDevice.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace vibe::audio
{
namespace
{
constexpr double sampleRateTolerance = 0.5; // Hz

nlohmann::json toJson (const juce::StringArray& strings)
{
    auto result = nlohmann::json::array();
    for (const auto& s : strings)
        result.push_back (s.toStdString());
    return result;
}

AudioDeviceError invalid (std::string message, const char* path, nlohmann::json supported = nullptr)
{
    nlohmann::json data{{"path", path}};
    if (!supported.is_null())
        data["supported"] = std::move (supported);
    return AudioDeviceError{AudioDeviceError::Kind::invalidParams, std::move (message), std::move (data)};
}

AudioDeviceError unsupported (const std::string& reason)
{
    return AudioDeviceError{AudioDeviceError::Kind::notSupported, reason, {{"reason", reason}}};
}

bool containsRate (const juce::Array<double>& rates, double rate)
{
    return std::any_of (rates.begin(), rates.end(),
                        [rate] (double r) { return std::abs (r - rate) <= sampleRateTolerance; });
}

AudioDeviceCapabilities capabilitiesOf (juce::AudioIODevice& device)
{
    return {device.getInputChannelNames().size(), device.getOutputChannelNames().size(),
            device.getAvailableSampleRates(), device.getAvailableBufferSizes(), device.getDefaultBufferSize()};
}
} // namespace

AudioDeviceSettings::AudioDeviceSettings (tracktion::Engine& engineToUse, bool testDevicesAvailable)
    : engine (engineToUse)
    , testDevices (testDevicesAvailable)
{
}

juce::AudioIODeviceType* AudioDeviceSettings::findType (const juce::String& name) const
{
    if (name == testDeviceTypeName && !testDevices)
        return nullptr; // never registered without test devices; checked again for safety
    for (auto* type : engine.getDeviceManager().deviceManager.getAvailableDeviceTypes())
        if (type != nullptr && type->getTypeName() == name)
            return type;
    return nullptr;
}

bool AudioDeviceSettings::hasDeviceTypes() const
{
    return !engine.getDeviceManager().deviceManager.getAvailableDeviceTypes().isEmpty();
}

std::optional<AudioDeviceSelection> AudioDeviceSettings::current() const
{
    auto& audioDeviceManager = engine.getDeviceManager().deviceManager;
    auto* device = audioDeviceManager.getCurrentAudioDevice();
    if (device == nullptr || !device->isOpen())
        return std::nullopt;

    const auto setup = audioDeviceManager.getAudioDeviceSetup();
    AudioDeviceSelection selection;
    selection.type = device->getTypeName();
    selection.outputDevice = setup.outputDeviceName;
    selection.inputDevice = setup.inputDeviceName;
    selection.sampleRate = device->getCurrentSampleRate();
    selection.bufferSize = device->getCurrentBufferSizeSamples();
    return selection;
}

std::variant<AudioDeviceCapabilities, std::string>
AudioDeviceSettings::capabilities (const AudioDeviceSelection& selection)
{
    auto* type = findType (selection.type);
    if (type == nullptr)
        return "audio device type '" + selection.type.toStdString() + "' is not available";

    // From the open device if it is the one asked for, otherwise from a probe instance (created, never opened), so
    // the open device is not instantiated twice. A type without separate inputs (ASIO, T-117) has one device for
    // input and output: the open device is the one asked for whatever its input is (switching its inputs on or off).
    // Many ASIO drivers do not allow a second instance of a running driver, so it must not be probed then.
    const auto now = current();
    auto* device = engine.getDeviceManager().deviceManager.getCurrentAudioDevice();
    if (now && device != nullptr && now->type == selection.type && now->outputDevice == selection.outputDevice &&
        (now->inputDevice == selection.inputDevice || !type->hasSeparateInputsAndOutputs()))
        return capabilitiesOf (*device);

    const std::unique_ptr<juce::AudioIODevice> probe (
        type->createDevice (selection.outputDevice, selection.inputDevice));
    if (probe == nullptr)
        return "cannot create the audio device '" + selection.outputDevice.toStdString() + "' (" +
               selection.type.toStdString() + ")";
    return capabilitiesOf (*probe);
}

std::string AudioDeviceSettings::open (const AudioDeviceSelection& selection)
{
    if (auto* type = findType (selection.type))
        type->scanForDevices();
    const auto caps = capabilities (selection);
    if (const auto* error = std::get_if<std::string> (&caps))
        return *error;
    return open (selection, std::get<AudioDeviceCapabilities> (caps));
}

std::string AudioDeviceSettings::open (const AudioDeviceSelection& selection, const AudioDeviceCapabilities& caps)
{
    auto& audioDeviceManager = engine.getDeviceManager().deviceManager;
    if (findType (selection.type) == nullptr)
        return "audio device type '" + selection.type.toStdString() + "' is not available";

    // Switching types with a device open makes JUCE sleep 1.5 s on the message thread (T-091 review).
    if (audioDeviceManager.getCurrentAudioDeviceType() != selection.type)
        audioDeviceManager.closeAudioDevice();
    audioDeviceManager.setCurrentAudioDeviceType (selection.type, true);

    const int numInputs = selection.inputDevice.isEmpty() ? 0 : caps.numInputs;
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.outputDeviceName = selection.outputDevice;
    setup.inputDeviceName = numInputs > 0 ? selection.inputDevice : juce::String();
    setup.sampleRate = selection.sampleRate;
    setup.bufferSize = selection.bufferSize;
    setup.useDefaultInputChannels = false;
    setup.inputChannels.clear();
    if (numInputs > 0)
        setup.inputChannels.setRange (0, numInputs, true);
    setup.useDefaultOutputChannels = false;
    setup.outputChannels.clear();
    setup.outputChannels.setRange (0, std::min (2, caps.numOutputs), true);

    const auto description = "'" + selection.outputDevice.toStdString() + "' (" + selection.type.toStdString() + ")";
    if (const auto error = audioDeviceManager.setAudioDeviceSetup (setup, true); error.isNotEmpty())
        return "cannot open " + description + ": " + error.toStdString();

    auto* device = audioDeviceManager.getCurrentAudioDevice();
    if (device == nullptr || !device->isOpen() || device->getTypeName() != selection.type)
        return description + " did not open";
    if (device->getActiveInputChannels().countNumberOfSetBits() != numInputs)
        return description + " opened without its inputs";
    if (selection.sampleRate > 0.0 &&
        std::abs (device->getCurrentSampleRate() - selection.sampleRate) > sampleRateTolerance)
        return description + " runs at " + std::to_string (device->getCurrentSampleRate()) + " Hz instead of " +
               std::to_string (selection.sampleRate) + " Hz";
    if (selection.bufferSize > 0 && device->getCurrentBufferSizeSamples() != selection.bufferSize)
        return description + " runs with " + std::to_string (device->getCurrentBufferSizeSamples()) +
               " samples instead of " + std::to_string (selection.bufferSize);
    return {};
}

std::optional<AudioDeviceError> AudioDeviceSettings::select (const AudioDeviceRequest& request)
{
    if (!hasDeviceTypes())
        return unsupported ("this engine has no audio devices (offline only)");

    const auto previous = current();

    // Type.
    juce::String typeName;
    if (request.type)
        typeName = *request.type;
    else if (previous)
        typeName = previous->type;
    else
        return invalid ("no audio device is open: give a type", "params.type");

    auto* type = findType (typeName);
    if (type == nullptr)
    {
        juce::StringArray names;
        for (auto* t : engine.getDeviceManager().deviceManager.getAvailableDeviceTypes())
            if (t != nullptr)
                names.add (t->getTypeName());
        return invalid ("unknown audio device type '" + typeName.toStdString() + "'", "params.type", toJson (names));
    }

    type->scanForDevices();
    const auto outputs = type->getDeviceNames (false);
    const auto inputs = type->getDeviceNames (true);
    const bool sameType = previous && previous->type == typeName;

    // Output device.
    juce::String output;
    if (request.outputDevice)
    {
        if (!outputs.contains (*request.outputDevice))
            return invalid ("unknown output device '" + request.outputDevice->toStdString() + "' of type '" +
                                typeName.toStdString() + "'",
                            "params.outputDevice", toJson (outputs));
        output = *request.outputDevice;
    }
    else if (sameType)
    {
        output = previous->outputDevice;
    }
    else
    {
        if (outputs.isEmpty())
            return unsupported ("the audio device type '" + typeName.toStdString() + "' has no output device");
        const auto index = type->getDefaultDeviceIndex (false);
        output = outputs[juce::isPositiveAndBelow (index, outputs.size()) ? index : 0];
    }

    // Input device. A type without separate inputs has one device for both: its input is the output or none.
    const bool separate = type->hasSeparateInputsAndOutputs();
    juce::String input;
    if (request.inputDevice)
    {
        input = *request.inputDevice;
        if (input.isNotEmpty() && (!inputs.contains (input) || (!separate && input != output)))
            return invalid ("unknown input device '" + input.toStdString() + "' for output '" + output.toStdString() +
                                "' of type '" + typeName.toStdString() + "'",
                            "params.inputDevice", toJson (separate ? inputs : juce::StringArray (output)));
    }
    else if (sameType && previous->outputDevice == output)
    {
        input = previous->inputDevice;
    }
    else if (!separate && inputs.contains (output))
    {
        input = output; // e.g. "Vibe Test": its inputs come with the device
    }
    // else no input: separate input devices are opened only when asked for

    // What the target device supports (probed once; open() below reuses it).
    const auto probed = capabilities ({typeName, output, input, 0.0, 0});
    if (const auto* error = std::get_if<std::string> (&probed))
        return unsupported (*error);
    const auto& caps = std::get<AudioDeviceCapabilities> (probed);

    double sampleRate = 0.0;
    if (request.sampleRate)
    {
        if (!containsRate (caps.sampleRates, *request.sampleRate))
        {
            auto supported = nlohmann::json::array();
            for (const auto rate : caps.sampleRates)
                supported.push_back (rate);
            return invalid ("sample rate " + juce::String (*request.sampleRate).toStdString() +
                                " Hz is not supported by '" + output.toStdString() + "'",
                            "params.sampleRate", std::move (supported));
        }
        sampleRate = *request.sampleRate;
    }
    else if (previous && containsRate (caps.sampleRates, previous->sampleRate))
    {
        sampleRate = previous->sampleRate;
    }

    int bufferSize = 0;
    if (request.bufferSize)
    {
        if (!caps.bufferSizes.contains (*request.bufferSize))
        {
            auto supported = nlohmann::json::array();
            for (const auto size : caps.bufferSizes)
                supported.push_back (size);
            return invalid ("buffer size " + std::to_string (*request.bufferSize) + " is not supported by '" +
                                output.toStdString() + "'",
                            "params.bufferSize", std::move (supported));
        }
        bufferSize = *request.bufferSize;
    }
    else if (previous && caps.bufferSizes.contains (previous->bufferSize))
    {
        bufferSize = previous->bufferSize;
    }
    else if (caps.bufferSizes.contains (caps.defaultBufferSize))
    {
        bufferSize = caps.defaultBufferSize;
    }

    const AudioDeviceSelection target{typeName, output, input, sampleRate, bufferSize};
    if (!(previous && *previous == target))
    {
        if (const auto error = open (target, caps); !error.empty())
            return unsupported (error + "; " + recoverFromFailedOpen (previous));
    }

    if (const auto now = current())
        store (*now);
    return std::nullopt;
}

std::string AudioDeviceSettings::recoverFromFailedOpen (const std::optional<AudioDeviceSelection>& previous)
{
    auto& audioDeviceManager = engine.getDeviceManager().deviceManager;
    if (!previous)
    {
        audioDeviceManager.closeAudioDevice();
        return "no audio device is open";
    }

    const auto restoreError = open (*previous);
    if (restoreError.empty())
        return "the previous device was opened again";

    // Never leave the engine without a running device (T-070 review): the null device, as T-091 does when the
    // system output fails. It is not stored, so the next start tries the stored choice again.
    std::string reason = "the previous device could not be opened again either (" + restoreError + ")";
    if (findType (nullDeviceTypeName) != nullptr && previous->type != nullDeviceTypeName)
    {
        const auto nullError = open ({nullDeviceTypeName, nullDeviceName, {}, 0.0, 0});
        if (nullError.empty())
            return reason + "; fell back to the null device '" + nullDeviceTypeName + "' (nothing is audible)";
        reason += "; the null device did not open either (" + nullError + ")";
    }
    audioDeviceManager.closeAudioDevice();
    return reason + "; no audio device is open";
}

std::optional<AudioDeviceSelection> AudioDeviceSettings::stored() const
{
    const auto xml = engine.getPropertyStorage().getPropertiesFile().getXmlValue (audioDeviceSettingKey);
    if (xml == nullptr || !xml->hasAttribute ("type"))
        return std::nullopt;

    AudioDeviceSelection selection;
    selection.type = xml->getStringAttribute ("type");
    selection.outputDevice = xml->getStringAttribute ("outputDevice");
    selection.inputDevice = xml->getStringAttribute ("inputDevice");
    selection.sampleRate = std::max (0.0, xml->getDoubleAttribute ("sampleRate"));
    selection.bufferSize = std::max (0, xml->getIntAttribute ("bufferSize"));
    if (selection.type.isEmpty() || selection.outputDevice.isEmpty())
        return std::nullopt;
    return selection;
}

void AudioDeviceSettings::store (const AudioDeviceSelection& selection)
{
    if (selection.type == testDeviceTypeName && !testDevices)
        return;

    juce::XmlElement xml ("VIBEAUDIODEVICE");
    xml.setAttribute ("type", selection.type);
    xml.setAttribute ("outputDevice", selection.outputDevice);
    xml.setAttribute ("inputDevice", selection.inputDevice);
    xml.setAttribute ("sampleRate", selection.sampleRate);
    xml.setAttribute ("bufferSize", selection.bufferSize);

    auto& storage = engine.getPropertyStorage();
    storage.getPropertiesFile().setValue (audioDeviceSettingKey, &xml);
    storage.flushSettingsToDisk(); // a kill right after the command must not lose the choice
}
} // namespace vibe::audio
