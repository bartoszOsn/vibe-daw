#include "vibe/commands/TestDeviceCommands.h"

#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestDevices.h"

#include <vector>

namespace vibe::commands
{
namespace
{
using nlohmann::json;

json stringArray (const juce::StringArray& strings)
{
    auto result = json::array();
    for (const auto& s : strings)
        result.push_back (s.toStdString());
    return result;
}

json getDevices (EngineHost& host)
{
    auto& deviceManager = host.engine().getDeviceManager();
    auto& audioDeviceManager = deviceManager.deviceManager;

    json result;
    result["testDevices"] = host.testDevices() != nullptr;

    auto types = json::array();
    for (auto* type : audioDeviceManager.getAvailableDeviceTypes())
    {
        type->scanForDevices();
        types.push_back ({{"type", type->getTypeName().toStdString()},
                          {"outputDevices", stringArray (type->getDeviceNames (false))},
                          {"inputDevices", stringArray (type->getDeviceNames (true))}});
    }
    result["audioDeviceTypes"] = types;

    if (auto* device = audioDeviceManager.getCurrentAudioDevice())
    {
        juce::StringArray activeInputs;
        const auto inputNames = device->getInputChannelNames();
        const auto activeInputBits = device->getActiveInputChannels();
        for (int i = 0; i < inputNames.size(); ++i)
            if (activeInputBits[i])
                activeInputs.add (inputNames[i]);

        result["audioDevice"] = {{"type", device->getTypeName().toStdString()},
                                 {"name", device->getName().toStdString()},
                                 {"inputChannels", stringArray (inputNames)},
                                 {"activeInputChannels", stringArray (activeInputs)},
                                 {"outputChannels", stringArray (device->getOutputChannelNames())},
                                 {"sampleRate", device->getCurrentSampleRate()},
                                 {"bufferSize", device->getCurrentBufferSizeSamples()}};
    }
    else
    {
        result["audioDevice"] = nullptr;
    }

    auto audioInputs = json::array();
    for (auto* input : deviceManager.getWaveInputDevices())
        audioInputs.push_back ({{"id", input->getDeviceID().toStdString()},
                                {"name", input->getName().toStdString()},
                                {"enabled", input->isEnabled()}});
    result["audioInputs"] = audioInputs;

    auto midiInputs = json::array();
    for (const auto& input : deviceManager.getMidiInDevices())
        if (input != nullptr)
            midiInputs.push_back ({{"id", input->getDeviceID().toStdString()},
                                   {"name", input->getName().toStdString()},
                                   {"enabled", input->isEnabled()}});
    result["midiInputs"] = midiInputs;

    if (auto* test = host.testDevices())
    {
        const auto& input = test->audioInput();
        result["testAudioInput"] = {{"file", input.file().getFullPathName().toStdString()},
                                    {"fileChannels", input.fileChannels()},
                                    {"fileSampleRate", input.fileSampleRate()},
                                    {"lengthSamples", input.lengthSamples()}};
        result["testMidiInput"] = {{"id", audio::testMidiInputDeviceId().toStdString()},
                                   {"name", audio::testMidiInputName},
                                   {"delivered", test->midiInput().deliveredCount()},
                                   {"dropped", test->midiInput().droppedCount()},
                                   {"discarded", test->midiInput().discardedCount()}};
        const auto snapshot = test->clock()->read();
        result["streamSample"] = snapshot.has_value() ? snapshot->blockStartSample : std::int64_t{-1};
        result["tracktionStreamOffset"] = test->clock()->tracktionOffset();
    }

    return result;
}

json injectMidi (audio::TestDevices& test, const json& params)
{
    const auto invalid = [] (const std::string& message) { return CommandFailure (ErrorCode::invalidParams, message); };

    for (const auto& [key, value] : params.items())
        if (key != "events" && key != "relative" && key != "port")
            throw invalid ("unknown parameter '" + key + "'");

    if (!params.contains ("events") || !params.at ("events").is_array())
        throw invalid ("events must be an array");

    bool relative = false;
    if (params.contains ("relative") && !params.at ("relative").is_null())
    {
        if (!params.at ("relative").is_boolean())
            throw invalid ("relative must be a boolean");
        relative = params.at ("relative").get<bool>();
    }

    std::vector<audio::TestMidiEvent> events;
    for (const auto& item : params.at ("events"))
    {
        const auto index = std::to_string (events.size());
        if (!item.is_object() || !item.contains ("sampleTime") || !item.at ("sampleTime").is_number_integer() ||
            !item.contains ("bytes") || !item.at ("bytes").is_array())
            throw invalid ("events[" + index + "] needs an integer sampleTime and a bytes array");

        audio::TestMidiEvent event;
        event.sampleTime = item.at ("sampleTime").get<std::int64_t>();
        const auto& bytes = item.at ("bytes");
        if (bytes.empty() || bytes.size() > event.bytes.size())
            throw invalid ("events[" + index + "].bytes must hold 1 to 8 bytes");
        for (size_t i = 0; i < bytes.size(); ++i)
        {
            if (!bytes[i].is_number_integer() || bytes[i].get<int>() < 0 || bytes[i].get<int>() > 255)
                throw invalid ("events[" + index + "].bytes must be integers 0-255");
            event.bytes[i] = static_cast<std::uint8_t> (bytes[i].get<int>());
        }
        event.size = static_cast<int> (bytes.size());

        if (const auto error = audio::TestMidiInput::validate (event); !error.empty())
            throw invalid ("events[" + index + "]: " + error);

        events.push_back (event);
    }

    juce::String port (audio::testMidiInputName); // T-190
    if (params.contains ("port"))
    {
        if (!params.at ("port").is_string())
            throw invalid ("port must be a string");
        port = juce::String::fromUTF8 (params.at ("port").get<std::string>().c_str());
    }

    const auto injected = test.midiInput().inject (events, relative, port);
    if (!injected.error.empty())
        throw CommandFailure (ErrorCode::notSupported, injected.error, {{"reason", injected.error}});

    return {{"queued", events.size()}, {"referenceSample", injected.referenceSample}};
}
} // namespace

void registerTestDeviceCommands (CommandDispatcher& dispatcher, EngineHost& host)
{
    [[maybe_unused]] const bool addedGet =
        dispatcher.registerCustomCommand (CommandSpec{"test.getDevices", false, ProjectRequirement::none, false},
                                          [&host] (CommandContext&, const json&) { return getDevices (host); });
    jassert (addedGet);

    if (auto* test = host.testDevices())
    {
        [[maybe_unused]] const bool addedInject = dispatcher.registerCustomCommand (
            CommandSpec{"test.injectMidi", false, ProjectRequirement::none, false},
            [test] (CommandContext&, const json& params) { return injectMidi (*test, params); });
        jassert (addedInject);
    }
}
} // namespace vibe::commands
