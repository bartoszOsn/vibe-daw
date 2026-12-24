// T-070: audio and MIDI device settings commands (audio.getDevices, audio.setDevice, midi.listInputs,
// midi.setInputEnabled) at the command level, the stored choice across EngineHost restarts, and the T-069 follow-ups
// (queued test MIDI events across a device restart; the test device is never selectable or kept without test
// devices).

#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/AudioDeviceSettings.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/TestDeviceCommands.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <string>

using nlohmann::json;
using vibe::AudioDeviceMode;

namespace
{
using Clock = std::chrono::steady_clock;

vibe::EngineHostOptions hostOptions (const vibe::test::TempDir& settings, AudioDeviceMode mode)
{
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = mode;
    return options;
}

/** Pumps the message loop until `condition` holds (or the timeout passes); returns the condition. */
bool waitFor (const std::function<bool()>& condition, double timeoutSeconds = 10.0)
{
    const auto start = Clock::now();
    while (!condition())
    {
        if (std::chrono::duration<double> (Clock::now() - start).count() > timeoutSeconds)
            return false;
        vibe::test::pumpMessageLoop (10);
    }
    return true;
}

json call (vibe::commands::CommandDispatcher& dispatcher, const std::string& method,
           const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

std::string errorCode (const vibe::commands::CommandResult& result)
{
    REQUIRE_FALSE (result.ok());
    return std::string (vibe::commands::toString (result.error().code));
}

bool hasType (const json& devices, const std::string& name)
{
    for (const auto& type : devices.at ("types"))
        if (type.at ("name") == name)
            return true;
    return false;
}

json findMidiInput (const json& list, const std::string& id)
{
    for (const auto& input : list.at ("inputs"))
        if (input.at ("id") == id)
            return input;
    return nullptr;
}

/** Waits until the test MIDI input is listed (Tracktion builds its MIDI device list asynchronously). */
bool waitForTestMidiInput (vibe::commands::CommandDispatcher& dispatcher)
{
    const auto id = vibe::audio::testMidiInputDeviceId().toStdString();
    return waitFor ([&] { return !findMidiInput (call (dispatcher, "midi.listInputs"), id).is_null(); });
}
} // namespace

TEST_CASE ("T-070 AC1 selecting the test device at 48 kHz / 256 samples is reported by audio.getDevices",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    auto options = hostOptions (settings, AudioDeviceMode::test);
    options.sampleRate = 44100.0; // start elsewhere, so the selection really changes the device
    options.bufferSize = 512;
    vibe::EngineHost host (options);
    REQUIRE (host.audioDeviceError().empty());
    vibe::commands::CommandDispatcher dispatcher (host.engine());

    const auto before = call (dispatcher, "audio.getDevices");
    CHECK (hasType (before, vibe::audio::testDeviceTypeName));
    CHECK (hasType (before, vibe::audio::nullDeviceTypeName));
    REQUIRE (before.contains ("current"));
    CHECK (before.at ("current").at ("sampleRate") == 44100.0);
    CHECK (before.at ("current").at ("bufferSize") == 512);

    const auto selected =
        call (dispatcher, "audio.setDevice",
              {{"type", vibe::audio::testDeviceTypeName}, {"sampleRate", 48000}, {"bufferSize", 256}});
    const auto devices = call (dispatcher, "audio.getDevices");
    CHECK (selected == devices);
    const auto& current = devices.at ("current");
    CHECK (current.at ("type") == vibe::audio::testDeviceTypeName);
    CHECK (current.at ("outputDevice") == vibe::audio::testDeviceName);
    CHECK (current.at ("inputDevice") == vibe::audio::testDeviceName);
    CHECK (current.at ("sampleRate") == 48000.0);
    CHECK (current.at ("bufferSize") == 256);
    CHECK (current.at ("inputChannels") == json::array ({"Test In 1", "Test In 2"}));
    CHECK (current.at ("outputChannels").size() == 2);
    CHECK (current.at ("isNull") == true);
    CHECK (devices.at ("sampleRates") == json::array ({44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}));
    CHECK (devices.at ("bufferSizes") == json::array ({32, 64, 128, 256, 512, 1024, 2048, 4096}));

    // The device really runs with it.
    auto* device = host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice();
    REQUIRE (device != nullptr);
    CHECK (std::abs (device->getCurrentSampleRate() - 48000.0) < 1.0e-9);
    CHECK (device->getCurrentBufferSizeSamples() == 256);
    CHECK (device->getActiveInputChannels().countNumberOfSetBits() == 2);

    SECTION ("only the buffer size changes; the rest is kept")
    {
        const auto changed = call (dispatcher, "audio.setDevice", {{"bufferSize", 128}});
        CHECK (changed.at ("current").at ("type") == vibe::audio::testDeviceTypeName);
        CHECK (changed.at ("current").at ("sampleRate") == 48000.0);
        CHECK (changed.at ("current").at ("bufferSize") == 128);
        CHECK (changed.at ("current").at ("inputChannels").size() == 2);
    }

    SECTION ("switching to the null device and back")
    {
        const auto null = call (dispatcher, "audio.setDevice", {{"type", vibe::audio::nullDeviceTypeName}});
        CHECK (null.at ("current").at ("type") == vibe::audio::nullDeviceTypeName);
        CHECK (null.at ("current").at ("inputDevice") == "");
        CHECK (null.at ("current").at ("inputChannels").empty());
        CHECK (null.at ("current").at ("sampleRate") == 48000.0); // kept: the null device supports it
        CHECK (null.at ("current").at ("bufferSize") == 256);

        const auto test = call (dispatcher, "audio.setDevice", {{"type", vibe::audio::testDeviceTypeName}});
        CHECK (test.at ("current").at ("inputChannels").size() == 2);
    }

    SECTION ("transport.get reports the same device")
    {
        call (dispatcher, "project.new");
        const auto transport = call (dispatcher, "transport.get");
        CHECK (transport.at ("audioOutput").at ("type") == vibe::audio::testDeviceTypeName);
        CHECK (transport.at ("audioOutput").at ("sampleRate") == 48000.0);
        CHECK (transport.at ("audioOutput").at ("bufferSize") == 256);
    }
}

TEST_CASE ("T-070 AC2 the device choice and MIDI input state persist across an engine restart",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    const auto midiId = vibe::audio::testMidiInputDeviceId().toStdString();

    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
        REQUIRE (host.audioDeviceError().empty());
        vibe::commands::CommandDispatcher dispatcher (host.engine());
        call (dispatcher, "audio.setDevice", {{"sampleRate", 96000}, {"bufferSize", 1024}});
        REQUIRE (waitForTestMidiInput (dispatcher));
        const auto disabled = call (dispatcher, "midi.setInputEnabled", {{"id", midiId}, {"enabled", false}});
        CHECK (
            disabled ==
            json (
                {{"id", midiId}, {"name", vibe::audio::testMidiInputName}, {"enabled", false}, {"controller", false}}));
        CHECK (findMidiInput (call (dispatcher, "midi.listInputs"), midiId).at ("enabled") == false);
    }

    SECTION ("a test-device engine with the same settings folder starts with both")
    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test)); // options say 48 kHz / 256
        REQUIRE (host.audioDeviceError().empty());
        CHECK (host.audioDeviceMode() == AudioDeviceMode::test);
        vibe::commands::CommandDispatcher dispatcher (host.engine());
        const auto current = call (dispatcher, "audio.getDevices").at ("current");
        CHECK (current.at ("type") == vibe::audio::testDeviceTypeName);
        CHECK (current.at ("sampleRate") == 96000.0);
        CHECK (current.at ("bufferSize") == 1024);
        CHECK (current.at ("inputChannels").size() == 2);
        REQUIRE (waitForTestMidiInput (dispatcher));
        CHECK (findMidiInput (call (dispatcher, "midi.listInputs"), midiId).at ("enabled") == false);
    }

    SECTION ("an engine without test devices ignores and removes the test device choice")
    {
        {
            vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
            REQUIRE (host.audioDeviceError().empty());
            vibe::commands::CommandDispatcher dispatcher (host.engine());
            const auto devices = call (dispatcher, "audio.getDevices");
            CHECK_FALSE (hasType (devices, vibe::audio::testDeviceTypeName));
            CHECK (devices.at ("current").at ("type") == vibe::audio::nullDeviceTypeName);
            CHECK (devices.at ("current").at ("sampleRate") == 48000.0);
            CHECK (devices.at ("current").at ("bufferSize") == 256);
            CHECK_FALSE (host.deviceSettings()->stored().has_value());
        }
        // ... and the test MIDI input's settings are gone too: a later test run starts with it enabled.
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
        vibe::commands::CommandDispatcher dispatcher (host.engine());
        CHECK (call (dispatcher, "audio.getDevices").at ("current").at ("sampleRate") == 48000.0);
        REQUIRE (waitForTestMidiInput (dispatcher));
        CHECK (findMidiInput (call (dispatcher, "midi.listInputs"), midiId).at ("enabled") == true);
    }
}

TEST_CASE ("T-070 a null device choice persists in a headless engine", "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
        vibe::commands::CommandDispatcher dispatcher (host.engine());
        call (dispatcher, "audio.setDevice", {{"sampleRate", 44100}, {"bufferSize", 512}});
    }
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
    REQUIRE (host.audioDeviceError().empty());
    CHECK (host.audioDeviceRestoreError().empty());
    auto* device = host.nullAudioDevice();
    REQUIRE (device != nullptr);
    CHECK (std::abs (device->getCurrentSampleRate() - 44100.0) < 1.0e-9);
    CHECK (device->getCurrentBufferSizeSamples() == 512);
}

TEST_CASE ("T-070 a stored device that does not open at start-up is reported and the default device opens",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    const vibe::audio::AudioDeviceSelection unusable{vibe::audio::nullDeviceTypeName,
                                                     vibe::audio::nullDeviceName,
                                                     {},
                                                     1000.0,
                                                     256}; // below the null device's 8 kHz minimum
    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
        REQUIRE (host.deviceSettings() != nullptr);
        host.deviceSettings()->store (unusable); // store() does not validate, like a device that went away
    }

    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
    INFO ("restore error: " << host.audioDeviceRestoreError());
    CHECK (host.audioDeviceError().empty());
    CHECK (host.audioDeviceRestoreError().find ("did not open") != std::string::npos);
    CHECK (host.audioDeviceRestoreError().find (vibe::audio::nullDeviceTypeName) != std::string::npos);
    auto* device = host.nullAudioDevice();
    REQUIRE (device != nullptr);
    CHECK (std::abs (device->getCurrentSampleRate() - vibe::audio::defaultNullSampleRate) < 1.0e-9);
    // The choice stays stored for a later start.
    REQUIRE (host.deviceSettings() != nullptr);
    CHECK (host.deviceSettings()->stored() == std::optional (unusable));
}

TEST_CASE ("T-070 a device that does not open is rolled back to the previous device",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    REQUIRE (host.testDevices() != nullptr);
    vibe::commands::CommandDispatcher dispatcher (host.engine());
    auto* deviceSettings = host.deviceSettings();
    REQUIRE (deviceSettings != nullptr);

    SECTION ("switching type: the previous device (Vibe Null) is opened again")
    {
        call (dispatcher, "audio.setDevice",
              {{"type", vibe::audio::nullDeviceTypeName}, {"sampleRate", 44100}, {"bufferSize", 512}});
        const auto before = call (dispatcher, "audio.getDevices");
        const auto storedBefore = deviceSettings->stored();

        // Every open of the test device fails (a type switch opens the new type's device more than once: JUCE's
        // setCurrentAudioDeviceType opens its last setup before the requested one is applied).
        host.testDevices()->failNextOpens (-1);
        const auto failed = dispatcher.dispatch (
            "audio.setDevice", {{"type", vibe::audio::testDeviceTypeName}, {"sampleRate", 48000}, {"bufferSize", 256}});
        host.testDevices()->failNextOpens (0);
        INFO (failed.toJson().dump());
        CHECK (errorCode (failed) == "not_supported");
        CHECK (failed.error().message.find ("refused to open") != std::string::npos);
        CHECK (failed.error().message.find ("previous device was opened again") != std::string::npos);

        CHECK (call (dispatcher, "audio.getDevices") == before);
        CHECK (deviceSettings->stored() == storedBefore);
        auto* device = host.nullAudioDevice();
        REQUIRE (device != nullptr);
        CHECK (waitFor ([&] { return device->getCallbackCount() > 10; }));
    }

    SECTION ("same type: the previous setup of the test device is opened again")
    {
        call (dispatcher, "audio.setDevice", {{"sampleRate", 48000}, {"bufferSize", 256}});
        const auto before = call (dispatcher, "audio.getDevices");

        host.testDevices()->failNextOpens (1);
        const auto failed = dispatcher.dispatch ("audio.setDevice", {{"sampleRate", 44100}});
        INFO (failed.toJson().dump());
        CHECK (errorCode (failed) == "not_supported");
        CHECK (failed.error().message.find ("previous device was opened again") != std::string::npos);

        CHECK (call (dispatcher, "audio.getDevices") == before);
        CHECK (std::abs (deviceSettings->stored()->sampleRate - 48000.0) < 1.0e-9);
        auto* device = host.nullAudioDevice();
        REQUIRE (device != nullptr);
        CHECK (device->hasTestInputs());
        CHECK (waitFor ([&] { return device->getCallbackCount() > 10; }));
    }
}

TEST_CASE ("T-070 if the previous device does not reopen either, the engine falls back to the null device",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    REQUIRE (host.testDevices() != nullptr);
    vibe::commands::CommandDispatcher dispatcher (host.engine());
    auto* deviceSettings = host.deviceSettings();
    REQUIRE (deviceSettings != nullptr);

    call (dispatcher, "audio.setDevice", {{"sampleRate", 48000}, {"bufferSize", 256}}); // stores the test device
    const auto storedBefore = deviceSettings->stored();
    REQUIRE (storedBefore.has_value());

    host.testDevices()->failNextOpens (-1); // the test device refuses every open, also the rollback
    const auto failed = dispatcher.dispatch ("audio.setDevice", {{"sampleRate", 44100}});
    INFO (failed.toJson().dump());
    CHECK (errorCode (failed) == "not_supported");
    CHECK (failed.error().message.find ("could not be opened again either") != std::string::npos);
    CHECK (failed.error().message.find ("fell back to the null device") != std::string::npos);

    // A running null device, not no device; the fallback is not stored.
    const auto devices = call (dispatcher, "audio.getDevices");
    REQUIRE (devices.contains ("current"));
    CHECK (devices.at ("current").at ("type") == vibe::audio::nullDeviceTypeName);
    auto* device = host.nullAudioDevice();
    REQUIRE (device != nullptr);
    CHECK_FALSE (device->hasTestInputs());
    CHECK (waitFor ([&] { return device->getCallbackCount() > 10; }));
    CHECK (deviceSettings->stored() == storedBefore);

    // Once the device opens again it can be selected again.
    host.testDevices()->failNextOpens (0);
    const auto reselected = call (dispatcher, "audio.setDevice", {{"type", vibe::audio::testDeviceTypeName}});
    CHECK (reselected.at ("current").at ("type") == vibe::audio::testDeviceTypeName);
}

TEST_CASE ("T-070 AC3 an unsupported sample rate returns invalid_params and keeps the previous device",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    vibe::commands::CommandDispatcher dispatcher (host.engine());

    call (dispatcher, "audio.setDevice", {{"sampleRate", 48000}, {"bufferSize", 256}});
    const auto before = call (dispatcher, "audio.getDevices");
    auto* deviceBefore = host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice();
    const auto callbacksBefore = host.nullAudioDevice()->getCallbackCount();

    const auto rejected = dispatcher.dispatch ("audio.setDevice", {{"sampleRate", 22050}});
    CHECK (errorCode (rejected) == "invalid_params");
    CHECK (rejected.error().data.at ("path") == "params.sampleRate");
    CHECK (rejected.error().data.at ("supported") == before.at ("sampleRates"));

    // The same device object keeps running with the same setup (it was not even reopened).
    CHECK (call (dispatcher, "audio.getDevices") == before);
    CHECK (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice() == deviceBefore);
    CHECK (waitFor ([&] { return host.nullAudioDevice()->getCallbackCount() > callbacksBefore + 10; }));

    SECTION ("also when switching type at the same time")
    {
        const auto mixed =
            dispatcher.dispatch ("audio.setDevice", {{"type", vibe::audio::nullDeviceTypeName}, {"sampleRate", 1000}});
        CHECK (errorCode (mixed) == "invalid_params");
        CHECK (call (dispatcher, "audio.getDevices") == before);
    }

    SECTION ("other invalid requests keep the device too")
    {
        CHECK (errorCode (dispatcher.dispatch ("audio.setDevice", {{"bufferSize", 300}})) == "invalid_params");
        CHECK (errorCode (dispatcher.dispatch ("audio.setDevice", {{"type", "No Such Type"}})) == "invalid_params");
        CHECK (errorCode (dispatcher.dispatch ("audio.setDevice", {{"outputDevice", "No Such Device"}})) ==
               "invalid_params");
        CHECK (errorCode (dispatcher.dispatch ("audio.setDevice", {{"inputDevice", "No Such Input"}})) ==
               "invalid_params");
        CHECK (errorCode (dispatcher.dispatch ("audio.setDevice", {{"sampleRate", 0}})) == "invalid_params");
        CHECK (call (dispatcher, "audio.getDevices") == before);
    }
}

TEST_CASE ("T-070 the test device can never be selected or stored without test devices",
           "[audio][realtime][devicesettings]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
    REQUIRE (host.audioDeviceError().empty());
    vibe::commands::CommandDispatcher dispatcher (host.engine());

    const auto rejected = dispatcher.dispatch ("audio.setDevice", {{"type", vibe::audio::testDeviceTypeName}});
    CHECK (errorCode (rejected) == "invalid_params");
    CHECK (rejected.error().data.at ("path") == "params.type");
    CHECK (rejected.error().data.at ("supported") == json::array ({vibe::audio::nullDeviceTypeName}));
    CHECK (call (dispatcher, "audio.getDevices").at ("current").at ("type") == vibe::audio::nullDeviceTypeName);

    // Even a direct store() of a test selection is refused.
    auto* deviceSettings = host.deviceSettings();
    REQUIRE (deviceSettings != nullptr);
    deviceSettings->store ({vibe::audio::testDeviceTypeName, vibe::audio::testDeviceName, {}, 48000.0, 256});
    CHECK_FALSE (deviceSettings->stored().has_value());

    // midi.listInputs never lists the test MIDI input here.
    vibe::test::pumpMessageLoop (200);
    CHECK (findMidiInput (call (dispatcher, "midi.listInputs"), vibe::audio::testMidiInputDeviceId().toStdString())
               .is_null());
    const auto unknown = dispatcher.dispatch (
        "midi.setInputEnabled", {{"id", vibe::audio::testMidiInputDeviceId().toStdString()}, {"enabled", true}});
    CHECK (errorCode (unknown) == "invalid_params");
}

TEST_CASE ("T-070 an offline-only engine reports no devices", "[devicesettings]")
{
    vibe::test::TestEngine testEngine;
    vibe::commands::CommandDispatcher dispatcher (testEngine.engine());
    const auto devices = call (dispatcher, "audio.getDevices");
    CHECK (devices.at ("types").empty());
    CHECK_FALSE (devices.contains ("current"));
    CHECK (devices.at ("sampleRates").empty());
    CHECK (errorCode (dispatcher.dispatch ("audio.setDevice", {{"sampleRate", 48000}})) == "not_supported");
    CHECK (call (dispatcher, "midi.listInputs").at ("inputs").is_array());
}

TEST_CASE ("T-070 queued test MIDI events are discarded when the test device restarts or switches to Vibe Null",
           "[audio][realtime][devicesettings][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    vibe::commands::CommandDispatcher dispatcher (host.engine());
    vibe::commands::registerTestDeviceCommands (dispatcher, host);
    REQUIRE (waitForTestMidiInput (dispatcher));
    auto& midi = host.testDevices()->midiInput();

    const auto counters = [&] { return call (dispatcher, "test.getDevices").at ("testMidiInput"); };
    // A note-on due 10 s from now: still queued when the device changes.
    const auto injectLater = [&]
    {
        call (dispatcher, "test.injectMidi",
              {{"events", {{{"sampleTime", 480000}, {"bytes", {144, 60, 100}}}}}, {"relative", true}});
    };

    SECTION ("buffer size change (the device restarts, its stream starts at sample 0 again)")
    {
        injectLater();
        call (dispatcher, "audio.setDevice", {{"bufferSize", 128}});
        CHECK (waitFor ([&] { return midi.discardedCount() == 1; }));
    }

    SECTION ("switch to Vibe Null (the test device stops)")
    {
        injectLater();
        call (dispatcher, "audio.setDevice", {{"type", vibe::audio::nullDeviceTypeName}});
        CHECK (waitFor ([&] { return midi.discardedCount() == 1; }));

        // Absolute events injected while the test device is stopped wait for its next stream...
        call (dispatcher, "test.injectMidi", {{"events", {{{"sampleTime", 0}, {"bytes", {144, 61, 100}}}}}});
        vibe::test::pumpMessageLoop (100);
        CHECK (midi.discardedCount() == 1);
        // ... and are delivered when it streams again.
        call (dispatcher, "audio.setDevice", {{"type", vibe::audio::testDeviceTypeName}});
        CHECK (waitFor ([&] { return midi.deliveredCount() == 1; }));
        CHECK (midi.discardedCount() == 1);
    }

    // Events injected after the change are delivered as usual (once the restarted device streams again).
    REQUIRE (waitFor ([&] { return host.testDevices()->clock()->read().has_value(); }));
    const auto delivered = midi.deliveredCount();
    call (dispatcher, "test.injectMidi",
          {{"events", {{{"sampleTime", 100}, {"bytes", {128, 60, 0}}}}}, {"relative", true}});
    CHECK (waitFor ([&] { return midi.deliveredCount() == delivered + 1; }));
    CHECK (counters().at ("discarded") == midi.discardedCount());
}
