// T-117: audio device types without separate inputs (JUCE's ASIO type: one driver is the input and the output
// device, hasSeparateInputsAndOutputs() false, the same names for inputs and outputs) through audio.getDevices /
// audio.setDevice. ASIO itself only exists in the Windows build and needs a driver, so a fake type with the same
// shape stands in for it. AC1 (the real "ASIO" type in the Windows desktop app) is checked by Windows CI with the
// line describeAudioDeviceTypes() produces, which is tested here too.

#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/app/AudioOutputCheck.h"
#include "vibe/audio/AudioDeviceSettings.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>
#include <memory>
#include <string>

using nlohmann::json;

namespace
{
constexpr const char* fakeTypeName = "Fake ASIO";

/** What the fake type saw, shared with its devices (which the AudioDeviceManager may destroy after the type). */
struct FakeDriverLog
{
    /** Device instances alive per driver name, and the most that were ever alive at once for one driver. */
    std::map<juce::String, int> alive;
    int maxAliveForOneDriver = 0;
    int created = 0;
    /** createDevice was asked for different input and output devices (JUCE's ASIO type asserts on that). */
    bool mixedDevicesRequested = false;
};

/** Like JUCE's ASIOAudioIODevice: the same channels whatever input name it was created with; 4 inputs, 2 outputs. */
class FakeAsioDevice final : public juce::AudioIODevice
{
public:
    FakeAsioDevice (const juce::String& driverName, std::shared_ptr<FakeDriverLog> logToUse)
        : juce::AudioIODevice (driverName, fakeTypeName)
        , log (std::move (logToUse))
    {
        auto& alive = log->alive[driverName];
        ++alive;
        ++log->created;
        log->maxAliveForOneDriver = std::max (log->maxAliveForOneDriver, alive);
    }

    ~FakeAsioDevice() override
    {
        close();
        --log->alive[getName()];
    }

    juce::StringArray getOutputChannelNames() override { return {"Out 1", "Out 2"}; }
    juce::StringArray getInputChannelNames() override { return {"In 1", "In 2", "In 3", "In 4"}; }
    juce::Array<double> getAvailableSampleRates() override { return {44100.0, 48000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {64, 128, 256}; }
    int getDefaultBufferSize() override { return 128; }

    juce::String open (const juce::BigInteger& inputChannels, const juce::BigInteger& outputChannels, double sampleRate,
                       int bufferSizeSamples) override
    {
        activeInputs = inputChannels;
        activeInputs.setRange (4, std::max (0, activeInputs.getHighestBit() + 1 - 4), false);
        activeOutputs = outputChannels;
        activeOutputs.setRange (2, std::max (0, activeOutputs.getHighestBit() + 1 - 2), false);
        rate = sampleRate > 0.0 ? sampleRate : 48000.0;
        bufferSize = bufferSizeSamples > 0 ? bufferSizeSamples : getDefaultBufferSize();
        opened = true;
        return {};
    }

    void close() override
    {
        stop();
        opened = false;
    }

    bool isOpen() override { return opened; }

    void start (juce::AudioIODeviceCallback* newCallback) override
    {
        if (newCallback == nullptr || callback != nullptr)
            return;
        newCallback->audioDeviceAboutToStart (this);
        callback = newCallback;
    }

    void stop() override
    {
        if (auto* previous = std::exchange (callback, nullptr))
            previous->audioDeviceStopped();
    }

    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return bufferSize; }
    double getCurrentSampleRate() override { return rate; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return activeOutputs; }
    juce::BigInteger getActiveInputChannels() const override { return activeInputs; }
    int getOutputLatencyInSamples() override { return bufferSize + 32; }
    int getInputLatencyInSamples() override { return bufferSize + 16; }

private:
    std::shared_ptr<FakeDriverLog> log;
    juce::BigInteger activeInputs;
    juce::BigInteger activeOutputs;
    double rate = 48000.0;
    int bufferSize = 128;
    bool opened = false;
    juce::AudioIODeviceCallback* callback = nullptr;
};

/** Like JUCE's ASIOAudioIODeviceType: drivers are both input and output devices. */
class FakeAsioType final : public juce::AudioIODeviceType
{
public:
    explicit FakeAsioType (std::shared_ptr<FakeDriverLog> logToUse)
        : juce::AudioIODeviceType (fakeTypeName)
        , log (std::move (logToUse))
    {
    }

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool = false) const override { return {"Driver A", "Driver B"}; }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice* device, bool) const override
    {
        return device == nullptr ? -1 : getDeviceNames().indexOf (device->getName());
    }
    bool hasSeparateInputsAndOutputs() const override { return false; }

    juce::AudioIODevice* createDevice (const juce::String& outputName, const juce::String& inputName) override
    {
        if (outputName.isNotEmpty() && inputName.isNotEmpty() && outputName != inputName)
        {
            log->mixedDevicesRequested = true;
            return nullptr;
        }
        const auto name = outputName.isNotEmpty() ? outputName : inputName;
        if (!getDeviceNames().contains (name))
            return nullptr;
        // JUCE's AudioIODeviceType API transfers ownership of a raw pointer to the caller.
        return std::make_unique<FakeAsioDevice> (name, log).release();
    }

private:
    std::shared_ptr<FakeDriverLog> log;
};

json call (vibe::commands::CommandDispatcher& dispatcher, const std::string& method,
           const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

json findType (const json& devices, const std::string& name)
{
    for (const auto& type : devices.at ("types"))
        if (type.at ("name") == name)
            return type;
    return nullptr;
}
} // namespace

TEST_CASE ("T-117 AC3 a single-device type (fake ASIO) is listed, selected with its inputs and switched like ASIO",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = vibe::AudioDeviceMode::test;
    vibe::EngineHost host (options);
    REQUIRE (host.audioDeviceError().empty());
    auto log = std::make_shared<FakeDriverLog>();
    host.engine().getDeviceManager().deviceManager.addAudioDeviceType (std::make_unique<FakeAsioType> (log));
    vibe::commands::CommandDispatcher dispatcher (host.engine());
    auto* deviceSettings = host.deviceSettings();
    REQUIRE (deviceSettings != nullptr);

    // audio.getDevices: one list of drivers, both as inputs and outputs.
    const auto listed = findType (call (dispatcher, "audio.getDevices"), fakeTypeName);
    REQUIRE (listed.is_object());
    CHECK (listed.at ("separateInputsAndOutputs") == false);
    CHECK (listed.at ("outputDevices") == json::array ({"Driver A", "Driver B"}));
    CHECK (listed.at ("inputDevices") == listed.at ("outputDevices"));

    // Switching to the type opens its default driver with all of its inputs (a guitar can be monitored at once).
    auto devices = call (dispatcher, "audio.setDevice", {{"type", fakeTypeName}});
    auto current = devices.at ("current");
    CHECK (current.at ("type") == fakeTypeName);
    CHECK (current.at ("outputDevice") == "Driver A");
    CHECK (current.at ("inputDevice") == "Driver A");
    CHECK (current.at ("inputChannels") == json::array ({"In 1", "In 2", "In 3", "In 4"}));
    CHECK (current.at ("outputChannels") == json::array ({"Out 1", "Out 2"}));
    CHECK (current.at ("bufferSize") == 256); // the previous device's buffer, which the driver supports (ADR-099)
    CHECK (devices.at ("sampleRates") == json::array ({44100.0, 48000.0}));
    CHECK (devices.at ("bufferSizes") == json::array ({64, 128, 256}));
    REQUIRE (deviceSettings->stored().has_value());
    CHECK (deviceSettings->stored()->type == fakeTypeName);
    CHECK (deviceSettings->stored()->inputDevice == "Driver A");

    // Another driver: its inputs come with it.
    current = call (dispatcher, "audio.setDevice", {{"outputDevice", "Driver B"}}).at ("current");
    CHECK (current.at ("outputDevice") == "Driver B");
    CHECK (current.at ("inputDevice") == "Driver B");
    CHECK (current.at ("inputChannels").size() == 4);

    // Inputs off and on again on the same driver: the running driver is never instantiated a second time (no probe
    // of the open device; many ASIO drivers allow only one instance).
    current = call (dispatcher, "audio.setDevice", {{"inputDevice", ""}}).at ("current");
    CHECK (current.at ("outputDevice") == "Driver B");
    CHECK (current.at ("inputDevice") == "");
    CHECK (current.at ("inputChannels").empty());
    CHECK (deviceSettings->stored()->inputDevice.isEmpty());
    current = call (dispatcher, "audio.setDevice", {{"inputDevice", "Driver B"}}).at ("current");
    CHECK (current.at ("inputDevice") == "Driver B");
    CHECK (current.at ("inputChannels").size() == 4);

    // Rate and buffer of the open driver.
    current = call (dispatcher, "audio.setDevice", {{"sampleRate", 44100}, {"bufferSize", 64}}).at ("current");
    CHECK (current.at ("sampleRate") == 44100.0);
    CHECK (current.at ("bufferSize") == 64);
    CHECK (current.at ("inputDevice") == "Driver B");

    // Another driver as input than the output is refused: the only input choice is the output driver itself.
    const auto before = call (dispatcher, "audio.getDevices");
    const auto refused = dispatcher.dispatch ("audio.setDevice", {{"inputDevice", "Driver A"}});
    INFO (refused.toJson().dump());
    REQUIRE_FALSE (refused.ok());
    CHECK (refused.error().code == vibe::commands::ErrorCode::invalidParams);
    CHECK (refused.error().data.at ("path") == "params.inputDevice");
    CHECK (refused.error().data.at ("supported") == json::array ({"Driver B"}));
    CHECK (call (dispatcher, "audio.getDevices") == before);

    // The UI's device change (output and input together): another driver without inputs.
    current = call (dispatcher, "audio.setDevice", {{"outputDevice", "Driver A"}, {"inputDevice", ""}}).at ("current");
    CHECK (current.at ("outputDevice") == "Driver A");
    CHECK (current.at ("inputDevice") == "");

    CHECK (log->maxAliveForOneDriver == 1);
    CHECK_FALSE (log->mixedDevicesRequested);

    // Back to the test device; the fake driver is closed.
    call (dispatcher, "audio.setDevice", {{"type", vibe::audio::testDeviceTypeName}});
    CHECK (log->alive["Driver A"] == 0);
    CHECK (log->alive["Driver B"] == 0);
}

TEST_CASE ("T-117 AC1 the smoke test logs the device types audio.getDevices reports", "[app][devicesettings]")
{
    vibe::schema::AudioDevices devices;
    vibe::schema::AudioDeviceType wasapi;
    wasapi.name = "Windows Audio";
    wasapi.outputDevices = {"Speakers", "Headphones"};
    vibe::schema::AudioDeviceType asio;
    asio.name = "ASIO"; // registered, but no driver installed (a CI runner)
    devices.types = {wasapi, asio};
    CHECK (vibe::app::describeAudioDeviceTypes (devices) ==
           R"(audio device types [{"devices":2,"name":"Windows Audio"},{"devices":0,"name":"ASIO"}])");

    // From a real audio.getDevices result, as the app's smoke test converts it.
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
    vibe::EngineHost host (options);
    vibe::commands::CommandDispatcher dispatcher (host.engine());
    const auto line =
        vibe::app::describeAudioDeviceTypes (call (dispatcher, "audio.getDevices").get<vibe::schema::AudioDevices>());
    CHECK (line == R"(audio device types [{"devices":1,"name":"Vibe Null"}])");
}
