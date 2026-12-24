#include "AudioDeviceCommands.h"

#include "vibe/EngineHost.h"
#include "vibe/audio/AudioDeviceSettings.h"
#include "vibe/audio/MidiControllers.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"

#include <algorithm>
#include <memory>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

std::vector<std::string> toStrings (const juce::StringArray& strings)
{
    std::vector<std::string> result;
    result.reserve (static_cast<size_t> (strings.size()));
    for (const auto& s : strings)
        result.push_back (s.toStdString());
    return result;
}

std::vector<std::string> activeChannelNames (const juce::StringArray& names, const juce::BigInteger& active)
{
    std::vector<std::string> result;
    for (int i = 0; i < names.size(); ++i)
        if (active[i])
            result.push_back (names[i].toStdString());
    return result;
}

schema::AudioDevices audioDevicesOf (tracktion::Engine& engine)
{
    schema::AudioDevices result;
    auto* settings = audioDeviceSettings (engine);
    if (settings == nullptr)
        return result; // offline-only engine: no device manager

    auto& audioDeviceManager = engine.getDeviceManager().deviceManager;
    for (auto* type : audioDeviceManager.getAvailableDeviceTypes())
    {
        if (type == nullptr)
            continue;
        type->scanForDevices();
        schema::AudioDeviceType info;
        info.name = type->getTypeName().toStdString();
        info.outputDevices = toStrings (type->getDeviceNames (false));
        info.inputDevices = toStrings (type->getDeviceNames (true));
        info.separateInputsAndOutputs = type->hasSeparateInputsAndOutputs();
        result.types.push_back (std::move (info));
    }

    const auto selection = settings->current();
    auto* device = audioDeviceManager.getCurrentAudioDevice();
    if (selection && device != nullptr)
    {
        schema::AudioDeviceSetup current;
        current.type = selection->type.toStdString();
        current.outputDevice = selection->outputDevice.toStdString();
        current.inputDevice = selection->inputDevice.toStdString();
        current.sampleRate = selection->sampleRate;
        current.bufferSize = std::max (0, selection->bufferSize);
        current.inputChannels = activeChannelNames (device->getInputChannelNames(), device->getActiveInputChannels());
        current.outputChannels =
            activeChannelNames (device->getOutputChannelNames(), device->getActiveOutputChannels());
        current.inputLatencySamples = std::max (0, device->getInputLatencyInSamples());
        current.outputLatencySamples = std::max (0, device->getOutputLatencyInSamples());
        current.isNull = audio::asNullRealtimeDevice (device) != nullptr;
        result.current = std::move (current);

        auto rates = device->getAvailableSampleRates();
        rates.sort();
        for (const auto rate : rates)
            result.sampleRates.push_back (rate);
        auto sizes = device->getAvailableBufferSizes();
        sizes.sort();
        for (const auto size : sizes)
            result.bufferSizes.push_back (size);
    }
    return result;
}

/** MIDI inputs a user can enable: hardware ports and virtual inputs, without Tracktion's per-track devices and its
    "All MIDI Ins" aggregate. */
std::vector<std::shared_ptr<tracktion::MidiInputDevice>> userMidiInputs (tracktion::Engine& engine)
{
    std::vector<std::shared_ptr<tracktion::MidiInputDevice>> inputs;
    for (auto& input : engine.getDeviceManager().getMidiInDevices())
        if (input != nullptr && !input->isTrackDevice() && input->getDeviceID() != "all_midi_in")
            inputs.push_back (input);
    std::sort (inputs.begin(), inputs.end(),
               [] (const auto& a, const auto& b) { return a->getName().compareNatural (b->getName()) < 0; });
    return inputs;
}

schema::MidiInput midiInputOf (tracktion::Engine& engine, const tracktion::MidiInputDevice& input)
{
    schema::MidiInput result;
    result.id = input.getDeviceID().toStdString();
    result.name = input.getName().toStdString();
    result.enabled = input.isEnabled();
    if (const auto* controllers = midiControllers (engine)) // T-190
    {
        result.controller = controllers->isController (input.getName());
        if (auto error = controllers->error (input.getDeviceID()); !error.empty())
            result.controllerError = std::move (error);
    }
    return result;
}

/** The input with this id; throws invalid_params if there is none. */
std::shared_ptr<tracktion::MidiInputDevice> requireMidiInput (tracktion::Engine& engine, const std::string& id)
{
    const auto inputs = userMidiInputs (engine);
    const auto it = std::find_if (inputs.begin(), inputs.end(),
                                  [&] (const auto& input) { return input->getDeviceID().toStdString() == id; });
    if (it != inputs.end())
        return *it;

    std::vector<std::string> ids;
    for (const auto& input : inputs)
        ids.push_back (input->getDeviceID().toStdString());
    throw CommandFailure (ErrorCode::invalidParams, "No MIDI input has the id \"" + id + "\" (see midi.listInputs)",
                          {{"path", "params.id"}, {"supported", ids}});
}
} // namespace

void registerAudioDeviceCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::AudioGetDevices> ([] (CommandContext& context, const schema::AudioGetDevicesParams&)
                                                     { return audioDevicesOf (context.engine()); },
                                                     ProjectRequirement::none);

    dispatcher.registerHandler<sc::AudioSetDevice> (
        [] (CommandContext& context, const schema::AudioSetDeviceParams& params)
        {
            auto* settings = audioDeviceSettings (context.engine());
            if (settings == nullptr)
            {
                const std::string reason = "this engine has no audio devices (offline only)";
                throw CommandFailure (ErrorCode::notSupported, reason, {{"reason", reason}});
            }

            audio::AudioDeviceRequest request;
            if (params.type)
                request.type = juce::String (*params.type);
            if (params.outputDevice)
                request.outputDevice = juce::String (*params.outputDevice);
            if (params.inputDevice)
                request.inputDevice = juce::String (*params.inputDevice);
            request.sampleRate = params.sampleRate;
            if (params.bufferSize)
            {
                // The schema bounds it below; above, no device has such a buffer.
                request.bufferSize = static_cast<int> (std::min<std::int64_t> (*params.bufferSize, 1 << 30));
            }

            if (const auto error = settings->select (request))
                throw CommandFailure (error->kind == audio::AudioDeviceError::Kind::invalidParams
                                          ? ErrorCode::invalidParams
                                          : ErrorCode::notSupported,
                                      error->message, error->data);
            return audioDevicesOf (context.engine());
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::MidiListInputs> (
        [] (CommandContext& context, const schema::MidiListInputsParams&)
        {
            schema::MidiListInputsResult result;
            for (const auto& input : userMidiInputs (context.engine()))
                result.inputs.push_back (midiInputOf (context.engine(), *input));
            return result;
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::MidiSetInputEnabled> (
        [] (CommandContext& context, const schema::MidiSetInputEnabledParams& params)
        {
            auto& engine = context.engine();
            const auto input = requireMidiInput (engine, params.id);

            // Tracktion stores the enabled state in the engine settings (per device) and rescans its MIDI devices.
            auto* controllers = midiControllers (engine);
            if (controllers != nullptr && controllers->isController (input->getName()))
            {
                if (params.enabled)
                    controllers->setController (*input, false); // T-190: Tracktion must not open a controller
            }
            else
            {
                input->setEnabled (params.enabled);
            }
            engine.getPropertyStorage().flushSettingsToDisk();
            return midiInputOf (engine, *input);
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::MidiSetInputController> (
        [] (CommandContext& context, const schema::MidiSetInputControllerParams& params)
        {
            auto& engine = context.engine();
            const auto input = requireMidiInput (engine, params.id);
            if (auto* controllers = midiControllers (engine))
                controllers->setController (*input, params.controller);
            return midiInputOf (engine, *input);
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
