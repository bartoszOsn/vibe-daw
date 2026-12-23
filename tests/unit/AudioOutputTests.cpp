// T-091: default audio output. AudioDeviceMode::system (desktop app) opens the system's default output or falls back
// to the real-time null device with a reason; every other mode (headless engine, tests) never registers or opens a
// system audio device. transport.get reports the device as `audioOutput`.
// AC1 (desktop app --smoke-test=audio-output) runs in the Windows CI job; checkAudioOutput() is tested here.
// AC2 is tested here (EngineHost + command layer) and over RPC against `vibe-engine --headless`
// (tests/rpc/test_transport.py).

#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/app/AppOptions.h"
#include "vibe/app/AudioOutputCheck.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::AudioDeviceMode;
using vibe::commands::CommandDispatcher;

namespace
{
std::vector<std::string> deviceTypeNames (vibe::EngineHost& host)
{
    std::vector<std::string> names;
    for (auto* type : host.engine().getDeviceManager().deviceManager.getAvailableDeviceTypes())
        names.push_back (type->getTypeName().toStdString());
    return names;
}

/** transport.get audioOutput through the command layer (a fresh project). */
json audioOutputOf (vibe::EngineHost& host)
{
    CommandDispatcher dispatcher (host.engine());
    REQUIRE (dispatcher.dispatch ("project.new").ok());
    const auto result = dispatcher.dispatch ("transport.get");
    INFO (result.toJson().dump());
    REQUIRE (result.ok());
    return result.value().at ("audioOutput");
}

vibe::EngineHostOptions testOptions (const vibe::test::TempDir& settings, AudioDeviceMode mode)
{
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = mode;
    return options;
}
} // namespace

TEST_CASE ("T-091 AC2 headless engine reports a null audio output and registers no system audio device type",
           "[audio][realtime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;

    // vibe-engine --headless uses AudioDeviceMode::nullRealtime (engine/src/main.cpp).
    vibe::EngineHost host (testOptions (settings, AudioDeviceMode::nullRealtime));
    REQUIRE (host.audioDeviceError().empty());
    CHECK (host.isHeadless());
    CHECK (host.audioDeviceMode() == AudioDeviceMode::nullRealtime);
    CHECK (host.audioDeviceFallbackReason().empty());

    // No system device type (WASAPI, CoreAudio, ALSA, ...) exists, so none can have been opened.
    CHECK (deviceTypeNames (host) == std::vector<std::string>{vibe::audio::nullDeviceTypeName});
    auto* device = host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice();
    REQUIRE (device != nullptr);
    CHECK (device->getTypeName() == juce::String (vibe::audio::nullDeviceTypeName));
    CHECK (vibe::audio::asNullRealtimeDevice (device) != nullptr);

    const auto output = audioOutputOf (host);
    CHECK (output.at ("isNull").get<bool>());
    CHECK (output.at ("type").get<std::string>() == std::string (vibe::audio::nullDeviceTypeName));
    CHECK (output.at ("name").get<std::string>() == std::string (vibe::audio::nullDeviceName));
    CHECK (output.at ("sampleRate").get<int>() == 48000);
    CHECK (output.at ("bufferSize").get<int>() == 256);
}

TEST_CASE ("T-091 engine without a device reports an empty null audio output", "[audio]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;

    vibe::EngineHost host (testOptions (settings, AudioDeviceMode::none));
    CHECK (host.isHeadless());
    CHECK (deviceTypeNames (host).empty());

    const auto output = audioOutputOf (host);
    CHECK (output == json{{"name", ""}, {"type", ""}, {"sampleRate", 0.0}, {"bufferSize", 0}, {"isNull", true}});
}

TEST_CASE ("T-091 system mode falls back to the null device with a reason when the system output cannot be opened",
           "[audio][realtime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;

    auto options = testOptions (settings, AudioDeviceMode::system);
    options.systemDeviceType = "No Such Audio Driver";
    vibe::EngineHost host (options);

    CHECK_FALSE (host.isHeadless());
    CHECK (host.audioDeviceError().empty());
    CHECK (host.audioDeviceMode() == AudioDeviceMode::nullRealtime);
    CHECK (host.audioDeviceFallbackReason().find ("No Such Audio Driver") != std::string::npos);
    REQUIRE (host.nullAudioDevice() != nullptr);

    const auto output = audioOutputOf (host);
    CHECK (output.at ("isNull").get<bool>());
    CHECK (output.at ("type").get<std::string>() == std::string (vibe::audio::nullDeviceTypeName));

    // The fallback really plays in real time.
    vibe::test::pumpMessageLoop (100);
    CHECK (host.nullAudioDevice()->getCallbackCount() > 0);
}

TEST_CASE ("T-091 system mode opens the platform's default output or falls back with a reason", "[audio][realtime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;

    vibe::EngineHost host (testOptions (settings, AudioDeviceMode::system));
    CHECK_FALSE (host.isHeadless());
    CHECK (host.audioDeviceError().empty());

    // The system device types are registered (CI machines usually have no device, so either outcome is valid).
    const auto types = deviceTypeNames (host);
    CHECK (std::find (types.begin(), types.end(), std::string (vibe::defaultSystemAudioDeviceType())) != types.end());

    const auto output = audioOutputOf (host);
    INFO (output.dump() << " fallback reason: " << host.audioDeviceFallbackReason());
    if (host.audioDeviceMode() == AudioDeviceMode::system)
    {
        CHECK (host.audioDeviceFallbackReason().empty());
        CHECK_FALSE (output.at ("isNull").get<bool>());
        CHECK (output.at ("type").get<std::string>() == std::string (vibe::defaultSystemAudioDeviceType()));
        CHECK (output.at ("sampleRate").get<double>() > 0.0);
        CHECK (output.at ("bufferSize").get<int>() > 0);
        CHECK (
            host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice()->getActiveInputChannels().isZero());
    }
    else
    {
        CHECK (host.audioDeviceMode() == AudioDeviceMode::nullRealtime);
        CHECK_FALSE (host.audioDeviceFallbackReason().empty());
        CHECK (output.at ("isNull").get<bool>());
    }
}

TEST_CASE ("T-091 a null device setup that cannot be honoured leaves no device open", "[audio][realtime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;

    auto options = testOptions (settings, AudioDeviceMode::nullRealtime);
    options.bufferSize = 300; // not offered by the device: JUCE picks another size
    vibe::EngineHost host (options);
    CHECK_FALSE (host.audioDeviceError().empty());
    CHECK (host.audioDeviceMode() == AudioDeviceMode::none);
    CHECK (host.nullAudioDevice() == nullptr);
    CHECK (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr);
    CHECK (audioOutputOf (host).at ("type").get<std::string>().empty());
}

TEST_CASE ("T-091 AC1 --smoke-test=audio-output command line", "[app]")
{
    using vibe::app::SmokeTestKind;
    const auto parse = [] (std::initializer_list<const char*> args)
    {
        juce::StringArray array;
        for (const auto* arg : args)
            array.add (arg);
        return vibe::app::parseAppOptions (array);
    };

    auto result = parse ({"--smoke-test"});
    REQUIRE (result.options.has_value());
    CHECK (result.options->smokeTest);
    CHECK (result.options->smokeTestKind == SmokeTestKind::ui);

    result = parse ({"--smoke-test=ui"});
    REQUIRE (result.options.has_value());
    CHECK (result.options->smokeTestKind == SmokeTestKind::ui);

    result = parse ({"--smoke-test=audio-output", "--smoke-test-timeout", "90"});
    REQUIRE (result.options.has_value());
    CHECK (result.options->smokeTest);
    CHECK (result.options->smokeTestKind == SmokeTestKind::audioOutput);
    CHECK (result.options->smokeTestTimeoutSeconds == 90);

    result = parse ({"--smoke-test=bogus"});
    CHECK_FALSE (result.options.has_value());
    CHECK (result.error.find ("bogus") != std::string::npos);

    result = parse ({});
    REQUIRE (result.options.has_value());
    CHECK_FALSE (result.options->smokeTest);

    CHECK (vibe::app::appUsage().find ("--smoke-test=audio-output") != std::string::npos);
}

TEST_CASE ("T-091 AC1 audio-output smoke check accepts a real device or a null fallback with a reason", "[app]")
{
    vibe::schema::AudioOutput real;
    real.name = "Speakers (Realtek Audio)";
    real.type = "Windows Audio";
    real.sampleRate = 48000.0;
    real.bufferSize = 480;
    real.isNull = false;

    vibe::schema::AudioOutput null;
    null.name = vibe::audio::nullDeviceName;
    null.type = vibe::audio::nullDeviceTypeName;
    null.sampleRate = 48000.0;
    null.bufferSize = 256;
    null.isNull = true;

    const auto realCheck = vibe::app::checkAudioOutput (real, {});
    CHECK (realCheck.passed);
    CHECK (realCheck.message.find ("Speakers (Realtek Audio)") != std::string::npos);

    const auto fallback = vibe::app::checkAudioOutput (null, "no Windows Audio output device found");
    CHECK (fallback.passed);
    CHECK (fallback.message.find ("no Windows Audio output device found") != std::string::npos);

    // A null output without a logged reason means the system device was never tried.
    CHECK_FALSE (vibe::app::checkAudioOutput (null, {}).passed);

    // Nothing open at all, or an inconsistent real device.
    CHECK_FALSE (vibe::app::checkAudioOutput (vibe::schema::AudioOutput{"", "", 0.0, 0, true}, "reason").passed);
    auto noRate = real;
    noRate.sampleRate = 0.0;
    CHECK_FALSE (vibe::app::checkAudioOutput (noRate, {}).passed);
}
