// T-016: transport.get / play / stop / setPosition / setTempo / setTimeSignature / setLoop.
// AC1 (position advances while playing, not after stop) is tested here on the real-time null device and over
// RPC against `vibe-engine --headless` (tests/rpc/test_transport.py).
// AC2: tempo change is undoable and reflected in project.get. The generic undo table in
// CommandDispatcherTests.cpp (T-005 AC3) covers the undoable transport commands as well.
// PlaybackController (review findings, docs/reports/T-016.md): `playing` is the real play-head state, an offline
// render stops playback for good (ScopedSuspend / freed playback context), and restarts are capped.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Project.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <utility>

using nlohmann::json;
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

void callExpectingError (CommandDispatcher& dispatcher, std::string_view method, const json& params, ErrorCode expected,
                         const std::string& expectedPath = {})
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    if (!expectedPath.empty())
        CHECK (result.error().data.at ("path").get<std::string>() == expectedPath);
}

std::string projectJson (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").dump();
}

std::string createMidiTrack (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
}

/** Seconds of the first clip on the first track (Tracktion's own storage). */
double firstClipStartSeconds (CommandDispatcher& dispatcher)
{
    auto& edit = dispatcher.context().requireProject().edit();
    const auto clipId =
        call (dispatcher, "project.get").at ("tracks").at (0).at ("clips").at (0).at ("id").get<std::string>();
    auto* clip = vibe::model::findMidiClip (edit, clipId);
    REQUIRE (clip != nullptr);
    return clip->getPosition().getStart().inSeconds();
}

void pumpFor (double seconds)
{
    const auto end = Clock::now() + std::chrono::duration<double> (seconds);
    while (Clock::now() < end)
        pumpMessageLoop (10);
}

double secondsSince (Clock::time_point start)
{
    return std::chrono::duration<double> (Clock::now() - start).count();
}

/** Samples a condition on every message-loop timer tick (also inside the nested dispatch loop of an offline
    render) and counts how often it was true. */
class ConditionProbe final : private juce::Timer
{
public:
    explicit ConditionProbe (std::function<bool()> conditionToSample)
        : condition (std::move (conditionToSample))
    {
        startTimer (2);
    }
    ~ConditionProbe() override { stopTimer(); }

    ConditionProbe (const ConditionProbe&) = delete;
    ConditionProbe& operator= (const ConditionProbe&) = delete;

    void finish() { stopTimer(); }
    [[nodiscard]] int samples() const noexcept { return ticks; }
    [[nodiscard]] int trueSamples() const noexcept { return hits; }

private:
    void timerCallback() override
    {
        ++ticks;
        if (condition())
            ++hits;
    }

    std::function<bool()> condition;
    int ticks = 0;
    int hits = 0;
};

/** Adds an audio track with a 4 s, 440 Hz sine clip at 0 s (test fixture only; there is no audio-clip command
    yet), so renders are deterministic and not silent. */
void addSineClipTrack (CommandDispatcher& dispatcher, const vibe::test::TempDir& dir)
{
    constexpr double sampleRate = 48000.0;
    constexpr int numSamples = 4 * 48000;
    const auto file = dir.file ("sine.wav");
    {
        juce::AudioBuffer<float> buffer (2, numSamples);
        for (int i = 0; i < numSamples; ++i)
        {
            const auto value =
                0.5f * static_cast<float> (std::sin (2.0 * juce::MathConstants<double>::pi * 440.0 * i / sampleRate));
            buffer.setSample (0, i, value);
            buffer.setSample (1, i, value);
        }
        REQUIRE (vibe::test::writeWav (file, buffer, sampleRate, 32));
    }

    auto& edit = dispatcher.context().requireProject().edit();
    const auto trackId =
        call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    auto* track = vibe::model::findAudioTrack (edit, trackId);
    REQUIRE (track != nullptr);
    const tracktion::ClipPosition position{{tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (4.0)}};
    REQUIRE (track->insertWaveClip ("sine", file, position, false) != nullptr);
}

float peakLevel (const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    juce::Range<float> levels[2];
    reader->readMaxLevels (0, reader->lengthInSamples, levels, 2);
    return std::max ({std::abs (levels[0].getStart()), std::abs (levels[0].getEnd()), std::abs (levels[1].getStart()),
                      std::abs (levels[1].getEnd())});
}

/** Plays, renders the same Edit offline with `render`, and checks that the render stopped playback for good
    (also while rendering) and that its output equals a render made without playback. */
void checkRenderDuringPlayback (CommandDispatcher& dispatcher, const vibe::test::TempDir& dir,
                                const std::function<vibe::RenderResult (const juce::File&)>& render)
{
    auto& project = dispatcher.context().requireProject();
    auto& edit = project.edit();

    const auto reference = render (dir.file ("reference.wav"));
    REQUIRE (reference.ok);
    CHECK (peakLevel (reference.file) > 0.1f);

    call (dispatcher, "transport.setPosition", {{"position", 2.0}});
    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    pumpFor (0.3);
    REQUIRE (call (dispatcher, "transport.get").at ("playing") == true);
    REQUIRE (edit.getTransport().isPlaying());

    ConditionProbe probe ([&edit] { return edit.getTransport().isPlaying() || vibe::model::isActuallyPlaying (edit); });
    const auto t0 = Clock::now();
    const auto during = render (dir.file ("during-playback.wav"));
    const auto renderSeconds = secondsSince (t0);
    probe.finish();
    REQUIRE (during.ok);

    INFO ("render took " << renderSeconds << " s, " << probe.samples() << " probe samples, transport playing in "
                         << probe.trueSamples());
    // The render must take longer than PlaybackController's 20 ms timer, otherwise this test proves nothing.
    REQUIRE (renderSeconds > 0.1);
    REQUIRE (probe.samples() > 10);
    CHECK (probe.trueSamples() == 0);

    // Like an export in Ableton Live: playback is stopped and stays stopped, the play request is cleared.
    CHECK_FALSE (edit.getTransport().isPlaying());
    CHECK_FALSE (project.playback().isPlayRequested());
    CHECK_FALSE (project.playback().isSuspended());
    const auto after = call (dispatcher, "transport.get");
    CHECK (after.at ("playing") == false);
    CHECK (after.at ("position").get<double>() > 2.0); // stopped where it was, not reset
    pumpFor (0.3);
    const auto later = call (dispatcher, "transport.get");
    CHECK (later.at ("playing") == false);
    CHECK (later.at ("position") == after.at ("position"));
    CHECK_FALSE (edit.getTransport().isPlaying());

    const auto comparison = vibe::test::compareAudioFiles (during.file, reference.file);
    INFO (comparison.summary);
    CHECK (comparison.equal);

    // Playback can be started again afterwards.
    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    pumpFor (0.3);
    const auto resumed = call (dispatcher, "transport.get");
    CHECK (resumed.at ("playing") == true);
    CHECK (resumed.at ("position").get<double>() > later.at ("position").get<double>());
    call (dispatcher, "transport.stop");
}

/** JUCE + EngineHost on the real-time null device (as `vibe-engine --headless`), settings in a temp folder. */
class RealtimeTestEngine final
{
public:
    explicit RealtimeTestEngine (int bufferSize = vibe::audio::defaultNullBufferSize)
        : host (makeOptions (settings, bufferSize))
    {
    }

    [[nodiscard]] vibe::EngineHost& engineHost() noexcept { return host; }

private:
    static vibe::EngineHostOptions makeOptions (const vibe::test::TempDir& dir, int bufferSize)
    {
        vibe::EngineHostOptions options;
        options.applicationName = "VibeDAWTests";
        options.settingsDirectory = dir.path();
        options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
        options.bufferSize = bufferSize;
        return options;
    }

    juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::EngineHost host;
};
} // namespace

TEST_CASE ("T-016 transport.get reports the default transport state of a new project", "[commands][transport]")
{
    vibe::test::TestEngine testEngine; // no audio device: audioOutput is empty and null (T-091)
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"tempoBpm", 90.0}, {"timeSignature", {{"numerator", 3}, {"denominator", 4}}}});

    const auto state = call (dispatcher, "transport.get");
    CHECK (state == json::parse (R"({"playing":false,"position":0.0,"positionSeconds":0.0,"tempoBpm":90.0,
        "timeSignature":{"numerator":3,"denominator":4},"loop":{"enabled":false,"start":0.0,"length":16.0},
        "metronome":{"enabled":false,"countInBars":0,"levelDb":-6.0},"recording":{"active":false,"trackIds":[]},
        "audioOutput":{"name":"","type":"","sampleRate":0.0,"bufferSize":0,"isNull":true}})"));
    CHECK (call (dispatcher, "project.get").at ("loop") == state.at ("loop"));
}

TEST_CASE ("T-016 AC2 transport.setTempo is undoable and reflected in project.get", "[commands][transport][undo]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    pumpMessageLoop();

    const auto before = projectJson (dispatcher);
    const auto result = call (dispatcher, "transport.setTempo", {{"tempoBpm", 92.5}});
    CHECK (result.at ("tempoBpm") == 92.5);
    CHECK (call (dispatcher, "project.get").at ("tempoBpm") == 92.5);
    CHECK (call (dispatcher, "transport.get").at ("tempoBpm") == 92.5);
    const auto after = projectJson (dispatcher);
    pumpMessageLoop();

    const auto undo = call (dispatcher, "edit.undo");
    CHECK (undo.at ("applied") == true);
    CHECK (undo.at ("description").get<std::string>() == "transport.setTempo");
    CHECK (projectJson (dispatcher) == before);
    CHECK (call (dispatcher, "project.get").at ("tempoBpm") == 120.0);
    pumpMessageLoop();

    CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
    CHECK (projectJson (dispatcher) == after);

    // The same tempo again changes nothing and adds no undo step.
    call (dispatcher, "edit.undo");
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 120.0}});
    CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));

    // The whole schema range works, beyond Tracktion's own 300 BPM UI limit.
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 999.0}});
    CHECK (call (dispatcher, "project.get").at ("tempoBpm") == 999.0);
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 20.0}});
    CHECK (call (dispatcher, "project.get").at ("tempoBpm") == 20.0);
    callExpectingError (dispatcher, "transport.setTempo", {{"tempoBpm", 1000.0}}, ErrorCode::invalidParams,
                        "params.tempoBpm");
    callExpectingError (dispatcher, "transport.setTempo", {{"tempoBpm", 19.5}}, ErrorCode::invalidParams,
                        "params.tempoBpm");
    callExpectingError (dispatcher, "transport.setTempo", json::object(), ErrorCode::invalidParams);
}

TEST_CASE ("T-016 project.new accepts tempos above Tracktion's 300 BPM UI limit", "[commands][transport]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"tempoBpm", 500.0}});
    CHECK (call (dispatcher, "project.get").at ("tempoBpm") == 500.0);
}

TEST_CASE ("T-016 a tempo change keeps clip, note, loop and playhead positions in beats", "[commands][transport]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    pumpMessageLoop();

    const auto trackId = createMidiTrack (dispatcher);
    const auto clip =
        call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", 4}, {"length", 6}}).at ("clip");
    const auto clipId = clip.at ("id").get<std::string>();
    call (dispatcher, "notes.add",
          {{"clipId", clipId},
           {"notes",
            {{{"pitch", 60}, {"start", 0.5}, {"length", 1}, {"velocity", 100}},
             {{"pitch", 67}, {"start", 3.25}, {"length", 0.75}, {"velocity", 90}}}}});
    call (dispatcher, "transport.setLoop", {{"start", 8}, {"length", 4}, {"enabled", true}});
    call (dispatcher, "transport.setPosition", {{"position", 6}});
    pumpMessageLoop();

    const auto clipsBefore = call (dispatcher, "project.get").at ("tracks").at (0).at ("clips");
    const auto notesBefore = call (dispatcher, "notes.list", {{"clipId", clipId}});
    CHECK (firstClipStartSeconds (dispatcher) == Catch::Approx (2.0)); // 4 beats at 120 BPM

    for (const double bpm : {90.0, 173.0, 999.0, 20.0})
    {
        INFO ("tempo " << bpm);
        const auto state = call (dispatcher, "transport.setTempo", {{"tempoBpm", bpm}});
        pumpMessageLoop();

        CHECK (call (dispatcher, "project.get").at ("tracks").at (0).at ("clips") == clipsBefore);
        CHECK (call (dispatcher, "notes.list", {{"clipId", clipId}}) == notesBefore);
        CHECK (state.at ("loop") == json ({{"enabled", true}, {"start", 8.0}, {"length", 4.0}}));
        CHECK (call (dispatcher, "transport.get").at ("position").get<double>() == Catch::Approx (6.0));
        // Tracktion stores seconds: the clip really moved in time.
        CHECK (firstClipStartSeconds (dispatcher) == Catch::Approx (4.0 * 60.0 / bpm));
    }

    // Undo of all four tempo changes restores the seconds and keeps the beats.
    for (int i = 0; i < 4; ++i)
        CHECK (call (dispatcher, "edit.undo").at ("description").get<std::string>() == "transport.setTempo");
    CHECK (call (dispatcher, "project.get").at ("tempoBpm") == 120.0);
    CHECK (call (dispatcher, "project.get").at ("tracks").at (0).at ("clips") == clipsBefore);
    CHECK (call (dispatcher, "notes.list", {{"clipId", clipId}}) == notesBefore);
    CHECK (call (dispatcher, "project.get").at ("loop") == json ({{"enabled", true}, {"start", 8.0}, {"length", 4.0}}));
    CHECK (firstClipStartSeconds (dispatcher) == Catch::Approx (2.0));
}

TEST_CASE ("T-016 transport.setTimeSignature is undoable and a beat stays a quarter note",
           "[commands][transport][undo]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    pumpMessageLoop();

    const auto trackId = createMidiTrack (dispatcher);
    call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", 3}, {"length", 3}});
    pumpMessageLoop();
    const auto before = projectJson (dispatcher);

    const auto state = call (dispatcher, "transport.setTimeSignature", {{"numerator", 6}, {"denominator", 8}});
    CHECK (state.at ("timeSignature") == json ({{"numerator", 6}, {"denominator", 8}}));
    CHECK (state.at ("tempoBpm") == 120.0);
    const auto project = call (dispatcher, "project.get");
    CHECK (project.at ("timeSignature") == json ({{"numerator", 6}, {"denominator", 8}}));
    CHECK (project.at ("tracks").at (0).at ("clips").at (0).at ("start") == 3.0);
    CHECK (project.at ("tracks").at (0).at ("clips").at (0).at ("length") == 3.0);
    // 3 quarter notes at 120 BPM = 1.5 s, also in 6/8.
    CHECK (firstClipStartSeconds (dispatcher) == Catch::Approx (1.5));
    pumpMessageLoop();

    CHECK (call (dispatcher, "edit.undo").at ("description").get<std::string>() == "transport.setTimeSignature");
    CHECK (projectJson (dispatcher) == before);

    // Same value: no undo step (the previous step is the set-up's clip.createMidi).
    call (dispatcher, "transport.setTimeSignature", {{"numerator", 4}, {"denominator", 4}});
    CHECK (call (dispatcher, "edit.undo").at ("description").get<std::string>() == "clip.createMidi");

    callExpectingError (dispatcher, "transport.setTimeSignature", {{"numerator", 4}, {"denominator", 3}},
                        ErrorCode::invalidParams, "params.denominator");
    callExpectingError (dispatcher, "transport.setTimeSignature", {{"numerator", 0}, {"denominator", 4}},
                        ErrorCode::invalidParams, "params.numerator");
    callExpectingError (dispatcher, "transport.setTimeSignature", {{"numerator", 33}, {"denominator", 4}},
                        ErrorCode::invalidParams, "params.numerator");
}

TEST_CASE ("T-016 transport.setLoop changes the loop, is undoable and validates the range",
           "[commands][transport][undo]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    pumpMessageLoop();
    const auto before = projectJson (dispatcher);

    auto state = call (dispatcher, "transport.setLoop", {{"start", 4}, {"length", 8}});
    CHECK (state.at ("loop") == json ({{"enabled", false}, {"start", 4.0}, {"length", 8.0}}));
    state = call (dispatcher, "transport.setLoop", {{"enabled", true}});
    CHECK (state.at ("loop") == json ({{"enabled", true}, {"start", 4.0}, {"length", 8.0}}));
    CHECK (call (dispatcher, "project.get").at ("loop") == state.at ("loop"));
    CHECK (dispatcher.context().requireProject().edit().getTransport().looping.get());

    // No-op: no undo step.
    call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 4}});
    CHECK (call (dispatcher, "edit.undo").at ("description").get<std::string>() == "transport.setLoop");
    CHECK (call (dispatcher, "project.get").at ("loop") ==
           json ({{"enabled", false}, {"start", 4.0}, {"length", 8.0}}));
    CHECK (call (dispatcher, "edit.undo").at ("description").get<std::string>() == "transport.setLoop");
    CHECK (projectJson (dispatcher) == before);
    CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));

    callExpectingError (dispatcher, "transport.setLoop", {{"length", 0.2}}, ErrorCode::invalidParams, "params.length");
    callExpectingError (dispatcher, "transport.setLoop", {{"length", 0}}, ErrorCode::invalidParams, "params.length");
    callExpectingError (dispatcher, "transport.setLoop", {{"start", -1}}, ErrorCode::invalidParams, "params.start");
    callExpectingError (dispatcher, "transport.setLoop", {{"start", 1.0e9}}, ErrorCode::invalidParams, "params.start");
    callExpectingError (dispatcher, "transport.setLoop", {{"length", 1.0e9}}, ErrorCode::invalidParams,
                        "params.length");
    callExpectingError (dispatcher, "transport.setLoop", {{"loop", true}}, ErrorCode::invalidParams);
    CHECK (projectJson (dispatcher) == before);
}

TEST_CASE ("T-016 play, stop and setPosition are not undoable and leave no undo step", "[commands][transport][undo]")
{
    vibe::test::TestEngine testEngine; // no audio device: play is accepted, the position does not move
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    pumpMessageLoop();
    const auto before = projectJson (dispatcher);

    auto state = call (dispatcher, "transport.setPosition", {{"position", 10.5}});
    CHECK (state.at ("position") == 10.5);
    CHECK (state.at ("positionSeconds").get<double>() == Catch::Approx (5.25));
    CHECK (call (dispatcher, "transport.get").at ("position") == 10.5);

    state = call (dispatcher, "transport.play");
    CHECK (state.at ("playing") == true);
    CHECK (call (dispatcher, "transport.play").at ("playing") == true); // idempotent
    state = call (dispatcher, "transport.stop");
    CHECK (state.at ("playing") == false);
    CHECK (call (dispatcher, "transport.stop").at ("playing") == false);

    CHECK (projectJson (dispatcher) == before);
    CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));

    callExpectingError (dispatcher, "transport.setPosition", {{"position", -1}}, ErrorCode::invalidParams,
                        "params.position");
    callExpectingError (dispatcher, "transport.setPosition", {{"position", 1.0e12}}, ErrorCode::invalidParams,
                        "params.position");
    callExpectingError (dispatcher, "transport.setPosition", json::object(), ErrorCode::invalidParams);
}

TEST_CASE ("T-016 transport commands need an open project", "[commands][transport]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    for (const auto* method : {"transport.get", "transport.play", "transport.pause", "transport.stop"})
        callExpectingError (dispatcher, method, json::object(), ErrorCode::noProject);
}

TEST_CASE ("T-016 AC1 on the real-time null device the position advances while playing and not after pause",
           "[commands][transport][realtime]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    {
        CommandDispatcher dispatcher (testEngine.engineHost().engine());
        call (dispatcher, "project.new", {{"tempoBpm", 120.0}});

        // Start right away (no settling time): PlaybackController must survive Tracktion's asynchronous set-up.
        CHECK (call (dispatcher, "transport.play").at ("playing") == true);
        pumpFor (0.3); // warm-up, not measured

        auto state = call (dispatcher, "transport.get");
        REQUIRE (state.at ("playing") == true);
        const auto t0 = Clock::now();
        const auto p0 = state.at ("positionSeconds").get<double>();
        pumpFor (1.5);
        state = call (dispatcher, "transport.get");
        const auto elapsed = secondsSince (t0);
        const auto advanced = state.at ("positionSeconds").get<double>() - p0;
        INFO ("wall " << elapsed << " s, advanced " << advanced << " s");
        std::cout << "T-016 AC1 measurement: wall " << elapsed << " s, position advanced " << advanced << " s"
                  << std::endl;
        CHECK (state.at ("playing") == true);
        CHECK (std::abs (advanced - elapsed) <= 0.1 * elapsed);
        // 120 BPM: two beats per second.
        CHECK (state.at ("position").get<double>() ==
               Catch::Approx (2.0 * state.at ("positionSeconds").get<double>()).margin (1.0e-6));

        const auto stopped = call (dispatcher, "transport.pause");
        CHECK (stopped.at ("playing") == false);
        const auto stoppedAt = stopped.at ("position").get<double>();
        CHECK (stoppedAt >= state.at ("position").get<double>());
        pumpFor (0.5);
        const auto later = call (dispatcher, "transport.get");
        CHECK (later.at ("playing") == false);
        CHECK (later.at ("position") == stopped.at ("position"));

        // Play resumes from where it was paused.
        call (dispatcher, "transport.play");
        pumpFor (0.3);
        CHECK (call (dispatcher, "transport.get").at ("position").get<double>() > stoppedAt);
        call (dispatcher, "transport.stop");
    }
}

// T-189: the playhead stays where playback stopped with transport.pause (before T-189: transport.stop).
// Regression (CI flake, ci-fix7): transport.get read 3.605333 beats 0.5 s after transport.stop had returned
// 3.594667, one 256-sample block at 48 kHz later. The play head was frozen by TransportControl::stop() one block
// after the position PlaybackController had read before stopping; when Tracktion's stored position already
// equalled that earlier read, setPosition() changed nothing and Tracktion's transport timer later copied the play
// head's (one block later) position into the transport position.
TEST_CASE ("T-016 AC1 after transport.pause the position stays exactly where transport.pause reported it",
           "[commands][transport][realtime]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    {
        CommandDispatcher dispatcher (testEngine.engineHost().engine());
        call (dispatcher, "project.new", {{"tempoBpm", 120.0}});

        for (int i = 0; i < 10; ++i)
        {
            INFO ("iteration " << i);
            REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
            pumpFor (0.05 + 0.0137 * i); // stop at varying phases of the audio block and Tracktion's timer
            const auto stopped = call (dispatcher, "transport.pause");
            REQUIRE (stopped.at ("playing") == false);

            // Longer than Tracktion's 200 ms hold-off after setPosition() plus a few of its timer ticks.
            const auto end = Clock::now() + std::chrono::milliseconds (350);
            while (Clock::now() < end)
            {
                pumpMessageLoop (20);
                const auto state = call (dispatcher, "transport.get");
                CHECK (state.at ("playing") == false);
                CHECK (state.at ("position") == stopped.at ("position"));
            }
        }
    }
}

TEST_CASE ("T-016 AC1 after transport.pause the play head and the transport position agree (short audio blocks)",
           "[commands][transport][realtime]")
{
    // 32-sample blocks (0.67 ms) make it likely that the audio thread starts a block while transport.pause runs.
    RealtimeTestEngine testEngine (32);
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    {
        CommandDispatcher dispatcher (testEngine.engineHost().engine());
        call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
        auto& transport = dispatcher.context().requireProject().edit().getTransport();

        int mismatches = 0;
        std::ostringstream log;
        constexpr int iterations = 60;
        for (int i = 0; i < iterations; ++i)
        {
            REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
            pumpFor (0.02 + 0.0011 * i);
            const auto stopped = call (dispatcher, "transport.pause");
            REQUIRE (stopped.at ("playing") == false);

            // Right after stop: the stopped play head, Tracktion's stored position and the reported position are
            // the same, so nothing (Tracktion's transport timer, a pending play-head jump) can move it later.
            auto* context = transport.getCurrentPlaybackContext();
            REQUIRE (context != nullptr);
            const auto playHead = context->getPosition();
            const auto stored = transport.getPosition();
            const auto pending = context->getPendingPositionChange();
            const auto reported = tracktion::TimePosition::fromSeconds (stopped.at ("positionSeconds").get<double>());
            if (playHead != stored || reported != stored || (pending && *pending != stored))
            {
                ++mismatches;
                log << "iteration " << i << ": play head " << playHead.inSeconds() << " s, stored "
                    << stored.inSeconds() << " s, reported " << reported.inSeconds() << " s, pending "
                    << (pending ? pending->inSeconds() : -1.0) << " s\n";
            }
        }
        INFO (log.str());
        CHECK (mismatches == 0);
    }
}

TEST_CASE ("T-016 track.create during playback does not stop the transport", "[commands][transport][realtime]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    {
        CommandDispatcher dispatcher (testEngine.engineHost().engine());
        call (dispatcher, "project.new");
        pumpFor (0.2);

        call (dispatcher, "transport.play");
        pumpFor (0.2);
        const auto t0 = Clock::now();
        const auto p0 = call (dispatcher, "transport.get").at ("positionSeconds").get<double>();

        // Tracks created while playing (each asks Tracktion for an asynchronous MIDI device rescan, which used to
        // rebuild the playback context on the first track); the message loop runs between commands as in the RPC
        // server.
        // `playing` is the real play-head state (it is false when the play head stops), and the position must
        // keep moving across each track's rebuilds.
        auto& edit = dispatcher.context().requireProject().edit();
        for (int i = 0; i < 4; ++i)
        {
            const auto before = call (dispatcher, "transport.get").at ("positionSeconds").get<double>();
            const auto trackStart = Clock::now();
            const auto trackId = createMidiTrack (dispatcher);
            call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", 0}, {"length", 4}});
            for (int k = 0; k < 10; ++k)
            {
                pumpMessageLoop (25);
                INFO ("track " << i << ", poll " << k);
                CHECK (call (dispatcher, "transport.get").at ("playing") == true);
                CHECK (vibe::model::isActuallyPlaying (edit));
            }
            const auto moved = call (dispatcher, "transport.get").at ("positionSeconds").get<double>() - before;
            const auto trackElapsed = secondsSince (trackStart);
            INFO ("track " << i << ": wall " << trackElapsed << " s, advanced " << moved << " s");
            CHECK (moved >= 0.5 * trackElapsed);
        }
        pumpFor (1.0);

        const auto state = call (dispatcher, "transport.get");
        const auto elapsed = secondsSince (t0);
        const auto advanced = state.at ("positionSeconds").get<double>() - p0;
        const auto restarts = dispatcher.context().requireProject().playback().restartCount();
        INFO ("wall " << elapsed << " s, advanced " << advanced << " s, restarts " << restarts);
        std::cout << "T-016 track.create during playback: wall " << elapsed << " s, advanced " << advanced
                  << " s, transport restarts " << restarts << std::endl;
        CHECK (state.at ("playing") == true);
        CHECK (edit.getTransport().isPlaying());
        CHECK (vibe::model::isActuallyPlaying (edit));
        // Tracktion's MIDI device list is built at start-up (EngineHost::initialiseDeviceManager), so the MIDI
        // rescan a new track asks for finds no change and leaves the playback context alone: nothing stops
        // playback here, so PlaybackController never needs to restart it.
        CHECK (restarts == 0);
        // Restarts (if Tracktion stopped playback) cost at most a few blocks each.
        CHECK (advanced >= 0.9 * elapsed);
        CHECK (advanced <= 1.1 * elapsed);
        call (dispatcher, "transport.stop");
    }
}

TEST_CASE ("T-016 an offline render of the playing project stops playback and is not affected by it",
           "[commands][transport][realtime][render]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    const vibe::test::TempDir dir;
    {
        CommandDispatcher dispatcher (testEngine.engineHost().engine());
        call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
        addSineClipTrack (dispatcher, dir);
        pumpFor (0.2);

        auto& project = dispatcher.context().requireProject();
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (60.0));

        SECTION ("through the project overload (PlaybackController::ScopedSuspend)")
        {
            checkRenderDuringPlayback (dispatcher, dir, [&] (const juce::File& file)
                                       { return vibe::renderToWav (project, range, file); });
        }

        SECTION ("on the Edit directly (the freed playback context marks the stop as deliberate)")
        {
            checkRenderDuringPlayback (dispatcher, dir, [&] (const juce::File& file)
                                       { return vibe::renderToWav (project.edit(), range, file); });
        }
    }
}

TEST_CASE ("T-016 PlaybackController::ScopedSuspend stops playback and ignores play while it exists",
           "[commands][transport]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    auto& project = dispatcher.context().requireProject();
    auto& playback = project.playback();

    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    {
        const vibe::model::PlaybackController::ScopedSuspend suspend (playback);
        CHECK (playback.isSuspended());
        CHECK_FALSE (playback.isPlayRequested());
        CHECK_FALSE (project.edit().getTransport().isPlaying());

        CHECK (call (dispatcher, "transport.play").at ("playing") == false);
        CHECK_FALSE (playback.isPlayRequested());
        {
            const vibe::model::PlaybackController::ScopedSuspend nested (playback);
            CHECK (playback.isSuspended());
        }
        CHECK (playback.isSuspended());
        pumpMessageLoop (100);
        CHECK_FALSE (project.edit().getTransport().isPlaying());
    }
    CHECK_FALSE (playback.isSuspended());
    CHECK (call (dispatcher, "transport.get").at ("playing") == false); // does not resume on its own
    CHECK (call (dispatcher, "transport.play").at ("playing") == true);
    call (dispatcher, "transport.stop");
}

TEST_CASE ("T-016 PlaybackController gives up when Tracktion refuses to start playback", "[commands][transport]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    auto& project = dispatcher.context().requireProject();

    // A loop shorter than Tracktion's 10 ms minimum (the command layer rejects it; Edits from elsewhere may
    // have one): TransportControl::performPlay() refuses to start. Written like a loaded file (no undo step).
    auto transportState = project.edit().getTransport().state;
    transportState.setProperty (vibe::model::loopStartProperty(), 0.0, nullptr);
    transportState.setProperty (vibe::model::loopLengthProperty(), 0.001, nullptr);
    transportState.setProperty (tracktion::IDs::looping, true, nullptr);
    vibe::model::syncLoopTimes (project.edit());

    CHECK (call (dispatcher, "transport.play").at ("playing") == false); // the real state, not the request
    pumpFor (0.6);                                                       // > maxConsecutiveRestarts * 20 ms

    const auto restarts = project.playback().restartCount();
    INFO ("restarts " << restarts);
    CHECK_FALSE (project.playback().isPlayRequested());
    CHECK (restarts >= vibe::model::PlaybackController::maxConsecutiveRestarts);
    CHECK (restarts <= vibe::model::PlaybackController::maxConsecutiveRestarts + 1);
    CHECK (call (dispatcher, "transport.get").at ("playing") == false);
    CHECK_FALSE (project.edit().getTransport().isPlaying());

    // No further attempts once given up.
    pumpFor (0.2);
    CHECK (project.playback().restartCount() == restarts);
}

TEST_CASE ("T-016 tempo, time signature and loop survive save and open", "[commands][transport][project][file]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 432.25}});
    call (dispatcher, "transport.setTimeSignature", {{"numerator", 5}, {"denominator", 8}});
    call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 2.5}, {"length", 6}});
    pumpMessageLoop();
    const auto saved = call (dispatcher, "project.get");

    const auto path = testEngine.tempDir().file ("Loop.vibe").getFullPathName().toStdString();
    call (dispatcher, "project.save", {{"path", path}});
    call (dispatcher, "project.new");
    const auto opened = call (dispatcher, "project.open", {{"path", path}}).at ("project");
    for (const auto* key : {"tempoBpm", "timeSignature", "loop", "tracks"})
        CHECK (opened.at (key) == saved.at (key));
    CHECK (opened.at ("loop") == json ({{"enabled", true}, {"start", 2.5}, {"length", 6.0}}));

    // Tracktion's loop points (seconds) follow the beats: 2.5 beats at 432.25 BPM.
    const auto range = dispatcher.context().requireProject().edit().getTransport().getLoopRange();
    CHECK (range.getStart().inSeconds() == Catch::Approx (2.5 * 60.0 / 432.25));
    CHECK (range.getEnd().inSeconds() == Catch::Approx (8.5 * 60.0 / 432.25));
}

// T-189: transport.pause keeps the playhead, transport.stop returns to where playback started, then to the song start.
namespace
{
/** The loudest output sample since the last reset(). */
class PeakTap final : public vibe::audio::OutputTap
{
public:
    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        float loudest = peak.load (std::memory_order_relaxed);
        for (int channel = 0; channel < numChannels; ++channel)
            for (int i = 0; i < numSamples; ++i)
                loudest = std::max (loudest, std::abs (channels[channel][i]));
        peak.store (loudest, std::memory_order_relaxed);
        blocks.fetch_add (1, std::memory_order_release);
    }

    void reset() noexcept { peak.store (0.0f, std::memory_order_relaxed); }
    [[nodiscard]] float level() const noexcept { return peak.load (std::memory_order_relaxed); }
    [[nodiscard]] int blockCount() const noexcept { return blocks.load (std::memory_order_acquire); }

private:
    std::atomic<float> peak{0.0f};
    std::atomic<int> blocks{0};
};

double positionOf (const json& state)
{
    return state.at ("position").get<double>();
}

/** Pumps until the playhead is at or after `beat`. */
void playUntil (CommandDispatcher& dispatcher, double beat)
{
    const auto end = Clock::now() + std::chrono::seconds (10);
    while (positionOf (call (dispatcher, "transport.get")) < beat && Clock::now() < end)
        pumpMessageLoop (5);
    REQUIRE (positionOf (call (dispatcher, "transport.get")) >= beat);
}

/** The transport is stopped at `beat` and stays there (longer than Tracktion's 200 ms hold-off, see ADR-048). */
void checkStaysAt (CommandDispatcher& dispatcher, double beat)
{
    for (int i = 0; i < 2; ++i)
    {
        const auto state = call (dispatcher, "transport.get");
        CHECK (state.at ("playing") == false);
        CHECK (positionOf (state) == Catch::Approx (beat).margin (1.0e-6));
        pumpFor (0.35);
    }
}
} // namespace

TEST_CASE ("T-189 AC1 Play, Pause, Play, Stop from beat 8: Pause keeps the playhead, Stop returns to the second Play, "
           "a further Stop goes to 0",
           "[commands][transport][realtime]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    CommandDispatcher dispatcher (testEngine.engineHost().engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    pumpFor (0.2);
    const auto before = projectJson (dispatcher);
    const auto history = call (dispatcher, "edit.getHistory");

    call (dispatcher, "transport.setPosition", {{"position", 8.0}});
    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    playUntil (dispatcher, 8.5);
    const auto paused = call (dispatcher, "transport.pause");
    CHECK (paused.at ("playing") == false);
    const auto pausedAt = positionOf (paused);
    CHECK (pausedAt >= 8.5);
    checkStaysAt (dispatcher, pausedAt);
    CHECK (call (dispatcher, "transport.pause").at ("position") ==
           paused.at ("position")); // pausing while paused changes nothing

    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    playUntil (dispatcher, pausedAt + 0.5);
    CHECK (call (dispatcher, "transport.play").at ("playing") == true); // while playing: not a new start
    const auto stopped = call (dispatcher, "transport.stop");
    CHECK (stopped.at ("playing") == false);
    CHECK (positionOf (stopped) == Catch::Approx (pausedAt).margin (1.0e-6));
    checkStaysAt (dispatcher, pausedAt);

    CHECK (call (dispatcher, "transport.stop").at ("position") == 0.0);
    checkStaysAt (dispatcher, 0.0);

    // Stop after a pause goes straight to the song start.
    call (dispatcher, "transport.setPosition", {{"position", 8.0}});
    call (dispatcher, "transport.play");
    playUntil (dispatcher, 8.2);
    call (dispatcher, "transport.pause");
    CHECK (call (dispatcher, "transport.stop").at ("position") == 0.0);

    // None of this is project state: same project (incl. dirty), same undo history.
    CHECK (projectJson (dispatcher) == before);
    CHECK (call (dispatcher, "edit.getHistory") == history);
}

TEST_CASE ("T-189 AC4 Stop returns to the start of playback with the loop on and after setPosition during playback",
           "[commands][transport][realtime]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    CommandDispatcher dispatcher (testEngine.engineHost().engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    pumpFor (0.2);

    SECTION ("loop on, started inside it: also after the playhead wrapped")
    {
        call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 4.0}, {"length", 1.0}});
        call (dispatcher, "transport.setPosition", {{"position", 4.5}});
        call (dispatcher, "transport.play");
        bool wrapped = false;
        const auto end = Clock::now() + std::chrono::seconds (5);
        while (!wrapped && Clock::now() < end)
        {
            pumpMessageLoop (5);
            wrapped = positionOf (call (dispatcher, "transport.get")) < 4.4;
        }
        REQUIRE (wrapped);
        CHECK (positionOf (call (dispatcher, "transport.stop")) == Catch::Approx (4.5).margin (1.0e-6));
        checkStaysAt (dispatcher, 4.5);
        CHECK (call (dispatcher, "transport.stop").at ("position") == 0.0); // outside the loop, not clamped into it
        checkStaysAt (dispatcher, 0.0);
    }

    SECTION ("loop on, started outside it: playback started at the loop start")
    {
        call (dispatcher, "transport.setLoop", {{"enabled", true}, {"start", 4.0}, {"length", 4.0}});
        call (dispatcher, "transport.setPosition", {{"position", 12.0}});
        call (dispatcher, "transport.play");
        pumpFor (0.3);
        CHECK (positionOf (call (dispatcher, "transport.stop")) == Catch::Approx (4.0).margin (1.0e-6));
        checkStaysAt (dispatcher, 4.0);
    }

    SECTION ("transport.setPosition during playback does not change the start; Pause stays after the jump")
    {
        call (dispatcher, "transport.setPosition", {{"position", 2.0}});
        call (dispatcher, "transport.play");
        pumpFor (0.2);
        call (dispatcher, "transport.setPosition", {{"position", 20.0}});
        playUntil (dispatcher, 20.2);
        CHECK (positionOf (call (dispatcher, "transport.stop")) == Catch::Approx (2.0).margin (1.0e-6));
        checkStaysAt (dispatcher, 2.0);

        call (dispatcher, "transport.play");
        pumpFor (0.2);
        call (dispatcher, "transport.setPosition", {{"position", 20.0}});
        playUntil (dispatcher, 20.2);
        const auto paused = positionOf (call (dispatcher, "transport.pause"));
        CHECK (paused >= 20.2);
        checkStaysAt (dispatcher, paused);
    }

    SECTION ("a tempo change during playback keeps the start at its beat")
    {
        call (dispatcher, "transport.setPosition", {{"position", 8.0}});
        call (dispatcher, "transport.play");
        pumpFor (0.2);
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 90.0}});
        CHECK (positionOf (call (dispatcher, "transport.stop")) == Catch::Approx (8.0).margin (1.0e-6));
    }
}

TEST_CASE ("T-189 Stop is silent: nothing sounds from the position the playhead returns to",
           "[commands][transport][realtime]")
{
    RealtimeTestEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    const vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engineHost().engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    const auto file = dir.file ("sine.wav");
    REQUIRE (vibe::test::writeSineWav (file, 4.0)); // beats 0 to 8
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (dispatcher, "clip.importAudio",
          {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0.0}});
    pumpFor (0.3);

    auto* device = vibe::audio::asNullRealtimeDevice (
        testEngine.engineHost().engine().getDeviceManager().deviceManager.getCurrentAudioDevice());
    REQUIRE (device != nullptr);
    PeakTap tap;
    struct ScopedTap
    {
        vibe::audio::NullRealtimeAudioIODevice& device;
        ~ScopedTap() { device.setOutputTap (nullptr); }
    } const detach{*device};
    device->setOutputTap (&tap);

    for (int i = 0; i < 8; ++i)
    {
        INFO ("iteration " << i);
        // Start in the clip, stop after its end: the output is silent before Stop, the start position is not.
        call (dispatcher, "transport.setPosition", {{"position", 7.0}});
        tap.reset();
        call (dispatcher, "transport.play");
        playUntil (dispatcher, 8.3);
        CHECK (tap.level() > 0.1f);
        tap.reset();
        pumpFor (0.03 + 0.0013 * i); // varying phases of the audio block
        CHECK (tap.level() < 1.0e-4f);
        const auto blocks = tap.blockCount();
        CHECK (positionOf (call (dispatcher, "transport.stop")) == Catch::Approx (7.0).margin (1.0e-6));
        pumpFor (0.1);
        CHECK (call (dispatcher, "transport.stop").at ("position") == 0.0);
        pumpFor (0.1);
        CHECK (tap.blockCount() > blocks + 10);
        CHECK (tap.level() < 1.0e-4f);
    }
}
