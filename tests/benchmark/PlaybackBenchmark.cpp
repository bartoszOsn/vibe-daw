// T-051: playback performance benchmark (PRD §8 "16 tracks, a few plugins, no dropouts"; thresholds per ADR-021,
// provisional until PM Q1).
//
// The benchmark project is built only through the command layer (CommandDispatcher), as the UI and MCP would:
// 16 MIDI tracks, each with the built-in synth + EQ + compressor, a 64-beat clip of eighth-note two-note chords and
// post-fader sends to 2 return tracks (reverb, delay), at 120 BPM (30 s = 60 beats).
//
// AC1: project.render of 30 s finishes >= 4x faster than real time.
// AC2: 30 s of real-time playback on the T-090 null device (48 kHz / 256 samples) has 0 audio-callback overruns.
//
// Build with the linux-release preset and -DVIBE_BUILD_BENCHMARKS=ON (debug timings are meaningless); run with
// `ctest --preset linux-release -L benchmark --output-on-failure`. Each test prints one greppable line starting with
// "T-051 BENCHMARK". Not part of the normal test suite (.github/workflows/benchmark.yml runs it weekly / on dispatch).

#include "support/TestEngine.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Transport.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>

using nlohmann::json;
using vibe::commands::CommandDispatcher;

namespace
{
using Clock = std::chrono::steady_clock;

constexpr int numTracks = 16;
constexpr double tempoBpm = 120.0;
constexpr double benchmarkSeconds = 30.0;
constexpr double benchmarkBeats = benchmarkSeconds * tempoBpm / 60.0; // 60 beats
constexpr double clipBeats = 64.0;                                    // a little longer than the measured range

/** ADR-021 provisional thresholds (tunable after PM Q1). */
constexpr double minOfflineSpeed = 4.0;
constexpr std::uint64_t maxOverruns = 0;

double secondsSince (Clock::time_point start)
{
    return std::chrono::duration<double> (Clock::now() - start).count();
}

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

/** Runs the message loop for `seconds` in short slices (as the engine does between RPC requests). */
void pumpFor (double seconds)
{
    const auto start = Clock::now();
    while (secondsSince (start) < seconds)
        vibe::test::pumpMessageLoop (10);
}

std::string createTrack (CommandDispatcher& dispatcher, const std::string& kind, const std::string& name)
{
    const auto id = call (dispatcher, "track.create", {{"kind", kind}, {"name", name}}).at ("track").at ("id");
    vibe::test::pumpMessageLoop (5);
    return id.get<std::string>();
}

/** Eighth-note two-note chords over the whole clip; each track has its own register and rhythm offset, so all 16
    synths play (and overlap) all the time. */
json benchmarkNotes (int track)
{
    auto notes = json::array();
    const int root = 36 + (track * 5) % 36;
    for (int step = 0; step < static_cast<int> (clipBeats * 2.0); ++step)
    {
        const double start = step * 0.5;
        const int pitch = root + (step + track) % 12;
        notes.push_back ({{"pitch", pitch}, {"start", start}, {"length", 0.45}, {"velocity", 90}});
        notes.push_back ({{"pitch", pitch + 7}, {"start", start}, {"length", 0.45}, {"velocity", 80}});
    }
    return notes;
}

/** Builds the benchmark project through the command layer (see the file comment). */
void buildBenchmarkProject (CommandDispatcher& dispatcher)
{
    call (dispatcher, "project.new", {{"tempoBpm", tempoBpm}});

    const auto reverbReturn = createTrack (dispatcher, "return", "Reverb");
    call (dispatcher, "device.addEffect", {{"trackId", reverbReturn}, {"pluginId", "reverb"}});
    const auto delayReturn = createTrack (dispatcher, "return", "Delay");
    call (dispatcher, "device.addEffect", {{"trackId", delayReturn}, {"pluginId", "delay"}});

    for (int i = 0; i < numTracks; ++i)
    {
        const auto track = createTrack (dispatcher, "midi", "Bench " + std::to_string (i + 1));
        call (dispatcher, "device.addInstrument", {{"trackId", track}, {"pluginId", "synth"}});
        call (dispatcher, "device.addEffect", {{"trackId", track}, {"pluginId", "eq"}});
        call (dispatcher, "device.addEffect", {{"trackId", track}, {"pluginId", "compressor"}});
        call (dispatcher, "mixer.setVolume", {{"trackId", track}, {"volumeDb", -18.0}});
        call (dispatcher, "send.add", {{"trackId", track}, {"returnTrackId", reverbReturn}, {"levelDb", -12.0}});
        call (dispatcher, "send.add", {{"trackId", track}, {"returnTrackId", delayReturn}, {"levelDb", -18.0}});

        const auto clip =
            call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", clipBeats}})
                .at ("clip")
                .at ("id");
        call (dispatcher, "notes.add", {{"clipId", clip}, {"notes", benchmarkNotes (i)}});
    }

    // The structure the benchmark claims to measure.
    const auto project = call (dispatcher, "project.get");
    int midiTracks = 0;
    int returns = 0;
    for (const auto& track : project.at ("tracks"))
    {
        const auto kind = track.at ("kind").get<std::string>();
        if (kind == "midi")
        {
            ++midiTracks;
            REQUIRE (track.at ("devices").size() == 3);
        }
        else if (kind == "return")
        {
            ++returns;
            REQUIRE (track.at ("devices").size() == 1);
        }
    }
    REQUIRE (midiTracks == numTracks);
    REQUIRE (returns == 2);
    vibe::test::pumpMessageLoop (50);
}

const char* buildType()
{
#if defined(NDEBUG)
    return "release";
#else
    return "debug (timings not meaningful)";
#endif
}
} // namespace

TEST_CASE ("T-051 AC1 offline render of 30 s of the benchmark project is at least 4x faster than real time",
           "[benchmark][render]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    buildBenchmarkProject (dispatcher);

    const auto file = testEngine.tempDir().file ("benchmark.wav");
    const json params = {
        {"path", file.getFullPathName().toStdString()}, {"start", 0}, {"end", benchmarkBeats}, {"sampleRate", 48000}};

    const auto start = Clock::now();
    const auto rendered = call (dispatcher, "project.render", params);
    const auto wall = secondsSince (start);
    const auto speed = benchmarkSeconds / wall;
    const auto peakDb = rendered.at ("peakDb").get<double>();

    std::ostringstream line;
    line << "T-051 BENCHMARK offline_render audio_seconds=" << benchmarkSeconds << " wall_seconds=" << wall
         << " speed=" << speed << "x threshold=" << minOfflineSpeed << "x peak_db=" << peakDb
         << " build=" << buildType();
    std::cout << line.str() << std::endl;
    INFO (line.str());

    // The render really contains the mix (not silence) and has the requested length.
    CHECK (rendered.at ("lengthSamples").get<std::int64_t>() == static_cast<std::int64_t> (benchmarkSeconds * 48000));
    CHECK (peakDb > -40.0);
    CHECK (speed >= minOfflineSpeed);
}

TEST_CASE ("T-051 AC2 30 s real-time playback of the benchmark project on the null device has 0 overruns",
           "[benchmark][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    auto* device = testEngine.engineHost().nullAudioDevice();
    REQUIRE (device != nullptr);

    CommandDispatcher dispatcher (testEngine.engine());
    buildBenchmarkProject (dispatcher);
    pumpFor (0.5); // let Tracktion finish its asynchronous device and graph set-up before playing

    const auto overrunsBefore = device->getOverrunCount();
    const auto resyncsBefore = device->getResyncCount();
    const auto callbacksBefore = device->getCallbackCount();

    // Overruns are counted from transport.play to transport.stop: the start of playback is included.
    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    const auto start = Clock::now();
    const auto p0 = call (dispatcher, "transport.get").at ("positionSeconds").get<double>();

    double masterPeakDb = -160.0;
    while (secondsSince (start) < benchmarkSeconds)
    {
        vibe::test::pumpMessageLoop (100);
        const auto meters = call (dispatcher, "mixer.getMeters");
        masterPeakDb = std::max (masterPeakDb, meters.at ("master").at ("peakDb").get<double>());
    }

    const auto state = call (dispatcher, "transport.get");
    const auto wall = secondsSince (start);
    const auto advanced = state.at ("positionSeconds").get<double>() - p0;
    const auto overruns = device->getOverrunCount() - overrunsBefore;
    const auto resyncs = device->getResyncCount() - resyncsBefore;
    const auto callbacks = device->getCallbackCount() - callbacksBefore;
    const auto restarts = dispatcher.context().requireProject().playback().restartCount();
    call (dispatcher, "transport.stop");

    std::ostringstream line;
    line << "T-051 BENCHMARK realtime_playback wall_seconds=" << wall << " position_advanced_seconds=" << advanced
         << " callbacks=" << callbacks << " overruns=" << overruns << " threshold=" << maxOverruns
         << " resyncs=" << resyncs << " transport_restarts=" << restarts << " master_peak_db=" << masterPeakDb
         << " sample_rate=" << device->getCurrentSampleRate() << " buffer=" << device->getCurrentBufferSizeSamples()
         << " realtime_priority=" << (device->hasRealtimePriority() ? "yes" : "no") << " build=" << buildType();
    std::cout << line.str() << std::endl;
    INFO (line.str());

    // It really played the project for the whole time.
    CHECK (state.at ("playing") == true);
    CHECK (wall >= benchmarkSeconds);
    CHECK (advanced >= 0.97 * benchmarkSeconds);
    CHECK (masterPeakDb > -40.0);
    CHECK (overruns <= maxOverruns);
}
