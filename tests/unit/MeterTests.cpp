// T-050: level metering (vibe::audio::LevelMeter, track and master meters, mixer.getMeters).
// AC1: during real-time headless playback of a synth clip the playing track's meter peak is > -30 dBFS and a silent
//      track reads below -100 dBFS (here on the null device; over RPC in tests/rpc/test_meters.py).
// AC2: mixer.meters notification rate while playing and after stop: tests/rpc/test_meters.py.
// AC3: no locks or allocations on the audio thread: reviewer check (LevelMeter::process, LevelMeterNode::process,
//      TrackFaderPlugin::applyToBuffer only touch atomics and preallocated buffers).

#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;
using vibe::audio::LevelMeter;
using vibe::audio::levelToMeterDb;
using vibe::audio::meterFloorDb;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
using Clock = std::chrono::steady_clock;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

void pumpFor (double seconds)
{
    const auto end = Clock::now() + std::chrono::duration<double> (seconds);
    while (Clock::now() < end)
        pumpMessageLoop (10);
}

std::vector<float> sine (float amplitude, int numSamples, double frequency = 1000.0, double rate = 48000.0)
{
    std::vector<float> samples (static_cast<std::size_t> (numSamples));
    for (int i = 0; i < numSamples; ++i)
        samples[static_cast<std::size_t> (i)] =
            amplitude * static_cast<float> (std::sin (juce::MathConstants<double>::twoPi * frequency * i / rate));
    return samples;
}

class RealtimeTestEngine final
{
public:
    RealtimeTestEngine()
        : host (makeOptions (settings))
    {
    }

    [[nodiscard]] tracktion::Engine& engine() noexcept { return host.engine(); }

private:
    static vibe::EngineHostOptions makeOptions (const vibe::test::TempDir& dir)
    {
        vibe::EngineHostOptions options;
        options.applicationName = "VibeDAWTests";
        options.settingsDirectory = dir.path();
        options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
        return options;
    }

    juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::EngineHost host;
};

bool isFloor (float db)
{
    return juce::exactlyEqual (db, meterFloorDb);
}

const json& trackMeter (const json& meters, const std::string& trackId)
{
    for (const auto& meter : meters.at ("tracks"))
        if (meter.at ("trackId") == trackId)
            return meter;
    FAIL ("no meter for track " << trackId << " in " << meters.dump());
    return meters; // unreachable
}
} // namespace

TEST_CASE ("T-050 LevelMeter measures peak and RMS of a stereo signal", "[meters]")
{
    LevelMeter meter;
    CHECK (juce::exactlyEqual (meter.read().peak[0], 0.0f));
    CHECK (isFloor (levelToMeterDb (meter.read().peak[0])));

    // 1 s of a -6.02 dBFS sine on the left, silence on the right, in 256-sample blocks.
    const auto left = sine (0.5f, 48000);
    const std::vector<float> right (left.size(), 0.0f);
    for (std::size_t start = 0; start + 256 <= left.size(); start += 256)
        meter.process (left.data() + start, right.data() + start, 256, 48000.0);

    const auto reading = meter.read();
    CHECK (levelToMeterDb (reading.peak[0]) == Catch::Approx (-6.02).margin (0.05));
    // Sine RMS = peak - 3.01 dB; after 1 s (3.3 time constants) the average has settled to within ~0.2 dB.
    CHECK (levelToMeterDb (reading.rms[0]) == Catch::Approx (-9.03).margin (0.3));
    CHECK (isFloor (levelToMeterDb (reading.peak[1])));
    CHECK (isFloor (levelToMeterDb (reading.rms[1])));
}

TEST_CASE ("T-050 LevelMeter peak falls after the signal stops and a mono block feeds both channels", "[meters]")
{
    LevelMeter meter;
    const auto loud = sine (1.0f, 4800);
    meter.process (loud.data(), loud.data(), static_cast<int> (loud.size()), 48000.0);
    CHECK (levelToMeterDb (meter.read().peak[0]) == Catch::Approx (0.0).margin (0.01));
    CHECK (juce::exactlyEqual (meter.read().peak[0], meter.read().peak[1]));

    // 0.5 s of silence: the peak falls by 24 dB/s * 0.5 s = 12 dB.
    const std::vector<float> silence (256, 0.0f);
    for (int block = 0; block < 24000 / 256; ++block)
        meter.process (silence.data(), silence.data(), 256, 48000.0);
    CHECK (levelToMeterDb (meter.read().peak[0]) == Catch::Approx (-12.0 * (24000 / 256) * 256 / 24000.0).margin (0.1));

    // A block without audio counts as silence.
    meter.process (nullptr, nullptr, 256, 48000.0);
    CHECK (meter.read().peak[0] < 1.0f);

    meter.reset();
    CHECK (isFloor (levelToMeterDb (meter.read().peak[0])));
}

TEST_CASE ("T-050 LevelMeter reads silence when nothing was processed for a while and ignores NaN", "[meters]")
{
    LevelMeter meter;
    const auto loud = sine (1.0f, 256);
    meter.process (loud.data(), loud.data(), 256, 48000.0);
    REQUIRE (levelToMeterDb (meter.read().peak[0]) > -1.0f);

    std::this_thread::sleep_for (std::chrono::milliseconds (LevelMeter::staleAfterMilliseconds + 100));
    CHECK (isFloor (levelToMeterDb (meter.read().peak[0])));
    CHECK (isFloor (levelToMeterDb (meter.read().rms[0])));

    // The next block starts from silence, not from the old peak.
    const auto quiet = sine (0.01f, 256);
    meter.process (quiet.data(), quiet.data(), 256, 48000.0);
    CHECK (levelToMeterDb (meter.read().peak[0]) == Catch::Approx (-40.0).margin (0.1));

    std::vector<float> broken (256, std::numeric_limits<float>::quiet_NaN());
    meter.process (broken.data(), broken.data(), 256, 48000.0);
    const auto afterNaN = meter.read();
    CHECK (std::isfinite (afterNaN.peak[0]));
    CHECK (std::isfinite (afterNaN.rms[0]));
}

TEST_CASE ("T-050 levelToMeterDb maps silence, NaN and tiny levels to the floor", "[meters]")
{
    CHECK (juce::exactlyEqual (levelToMeterDb (1.0f), 0.0f));
    CHECK (isFloor (levelToMeterDb (0.0f)));
    CHECK (isFloor (levelToMeterDb (-1.0f)));
    CHECK (isFloor (levelToMeterDb (std::numeric_limits<float>::quiet_NaN())));
    CHECK (isFloor (levelToMeterDb (1.0e-12f)));
    CHECK (levelToMeterDb (0.1f) == Catch::Approx (-20.0));
}

TEST_CASE ("T-050 mixer.getMeters lists every track and the master, silent while nothing plays", "[meters][commands]")
{
    vibe::test::TestEngine testEngine; // no audio device
    CommandDispatcher dispatcher (testEngine.engine());

    const auto noProject = dispatcher.dispatch ("mixer.getMeters");
    REQUIRE_FALSE (noProject.ok());
    CHECK (noProject.error().code == ErrorCode::noProject);

    call (dispatcher, "project.new");
    auto meters = call (dispatcher, "mixer.getMeters");
    CHECK (meters.at ("tracks") == json::array());

    const auto a = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    const auto b = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    meters = call (dispatcher, "mixer.getMeters");
    REQUIRE (meters.at ("tracks").size() == 2);
    CHECK (meters.at ("tracks").at (0).at ("trackId") == a);
    CHECK (meters.at ("tracks").at (1).at ("trackId") == b);

    const json silentChannel{{"peakDb", meterFloorDb}, {"rmsDb", meterFloorDb}};
    const json silentMeter{
        {"peakDb", meterFloorDb}, {"rmsDb", meterFloorDb}, {"channels", {silentChannel, silentChannel}}};
    CHECK (meters.at ("master") == silentMeter);
    auto expectedTrack = silentMeter;
    expectedTrack["trackId"] = a;
    CHECK (meters.at ("tracks").at (0) == expectedTrack);

    // A query: no undo step.
    CHECK_FALSE (call (dispatcher, "edit.getHistory").at ("canRedo").get<bool>());
    CHECK (call (dispatcher, "edit.getHistory").at ("undoDescription") == "track.create");
}

TEST_CASE ("T-050 AC1 during real-time playback the synth track meters loud and a silent track reads -inf",
           "[meters][commands][realtime]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (vibe::masterOutputMeter (testEngine.engine()) != nullptr);
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    pumpMessageLoop();

    const auto synthTrack =
        call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (dispatcher, "device.addInstrument", {{"trackId", synthTrack}});
    const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", synthTrack}, {"start", 0}, {"length", 16}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    json notes = json::array();
    for (int beat = 0; beat < 16; ++beat)
        notes.push_back ({{"pitch", 60}, {"start", beat}, {"length", 0.9}, {"velocity", 100}});
    call (dispatcher, "notes.add", {{"clipId", clip}, {"notes", notes}});

    // A silent MIDI track: an instrument, but no clip.
    const auto silentTrack =
        call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (dispatcher, "device.addInstrument", {{"trackId", silentTrack}});
    pumpMessageLoop (100);

    call (dispatcher, "transport.play");
    // Timing tolerance: sample the meters for up to 2 s; the synth track must exceed -30 dBFS at some point while
    // the silent track stays below -100 dBFS in every sample.
    double loudestSynth = meterFloorDb;
    double loudestMaster = meterFloorDb;
    double loudestSilent = meterFloorDb;
    const auto end = Clock::now() + std::chrono::seconds (2);
    while (Clock::now() < end && (loudestSynth <= -30.0 || loudestMaster <= -30.0))
    {
        pumpMessageLoop (50);
        const auto meters = call (dispatcher, "mixer.getMeters");
        loudestSynth = std::max (loudestSynth, trackMeter (meters, synthTrack).at ("peakDb").get<double>());
        loudestSilent = std::max (loudestSilent, trackMeter (meters, silentTrack).at ("peakDb").get<double>());
        loudestMaster = std::max (loudestMaster, meters.at ("master").at ("peakDb").get<double>());
    }
    INFO ("synth track peak " << loudestSynth << " dBFS, silent track " << loudestSilent << " dBFS, master "
                              << loudestMaster << " dBFS");
    CHECK (loudestSynth > -30.0);
    CHECK (loudestSilent < -100.0);
    CHECK (loudestMaster > -30.0);

    const auto meters = call (dispatcher, "mixer.getMeters");
    const auto& synthMeter = trackMeter (meters, synthTrack);
    CHECK (synthMeter.at ("channels").size() == 2);
    CHECK (synthMeter.at ("rmsDb").get<double>() <= synthMeter.at ("peakDb").get<double>());

    // After stop the levels fall (peak 24 dB/s) and reach silence within a few seconds.
    call (dispatcher, "transport.stop");
    const auto stoppedAt = Clock::now();
    double previousPeak = 0.0;
    bool silent = false;
    while (!silent && Clock::now() < stoppedAt + std::chrono::seconds (8))
    {
        pumpMessageLoop (100);
        const auto stopped = call (dispatcher, "mixer.getMeters");
        const auto synthPeak = trackMeter (stopped, synthTrack).at ("peakDb").get<double>();
        const auto masterPeak = stopped.at ("master").at ("peakDb").get<double>();
        CHECK (synthPeak <= previousPeak + 0.01);
        previousPeak = synthPeak;
        silent = juce::exactlyEqual (synthPeak, static_cast<double> (meterFloorDb)) &&
                 juce::exactlyEqual (masterPeak, static_cast<double> (meterFloorDb));
    }
    INFO ("silent " << std::chrono::duration<double> (Clock::now() - stoppedAt).count() << " s after stop");
    CHECK (silent);
}

TEST_CASE ("T-050 a muted track's meter reads silence and offline renders are not metered", "[meters][realtime]")
{
    RealtimeTestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    pumpMessageLoop();

    const auto track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (dispatcher, "device.addInstrument", {{"trackId", track}});
    const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 16}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    call (dispatcher, "notes.add", {{"clipId", clip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 16}}}}});
    call (dispatcher, "track.setMute", {{"trackId", track}, {"muted", true}});
    pumpMessageLoop (100);

    call (dispatcher, "transport.play");
    double loudest = meterFloorDb;
    for (int i = 0; i < 20; ++i)
    {
        pumpMessageLoop (50);
        const auto meters = call (dispatcher, "mixer.getMeters");
        loudest = std::max (loudest, trackMeter (meters, track).at ("peakDb").get<double>());
        loudest = std::max (loudest, meters.at ("master").at ("peakDb").get<double>());
    }
    CHECK (loudest < -100.0);
    call (dispatcher, "transport.stop");
    pumpFor (0.5);

    // Offline render (faster than real time) of the unmuted track: the meters stay silent.
    call (dispatcher, "track.setMute", {{"trackId", track}, {"muted", false}});
    vibe::test::TempDir out;
    call (dispatcher, "project.render",
          {{"path", out.file ("mix.wav").getFullPathName().toStdString()}, {"start", 0}, {"end", 8}});
    const auto meters = call (dispatcher, "mixer.getMeters");
    CHECK (trackMeter (meters, track).at ("peakDb").get<double>() < -100.0);
}
