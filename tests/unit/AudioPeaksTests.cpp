// T-023: waveform peaks query (clip.getPeaks).
// AC1: a full-scale square wave gives peaks of +-1.0 +- 0.01 in every bucket; a silent file all 0.
// AC2: the number of points is ceil(clip length in beats x pointsPerBeat); offset and gain are respected.
// AC3: a second call for the same file does not re-read it (cache hit counter).

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioPeaks.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double rate = 48000.0;
constexpr int samplesPerBeat = 24000; // 120 BPM (project default) at 48 kHz

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

void expectError (CommandDispatcher& dispatcher, std::string_view method, const json& params, ErrorCode expected,
                  const std::string& path = {})
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    if (!path.empty())
        CHECK (result.error().data.at ("path").get<std::string>() == path);
}

/** A buffer of `channels` x `samples` where sample i of every channel is `valueAt (i)`. */
template <typename Fn>
juce::AudioBuffer<float> makeBuffer (int channels, int samples, Fn valueAt)
{
    juce::AudioBuffer<float> buffer (channels, samples);
    for (int i = 0; i < samples; ++i)
        for (int ch = 0; ch < channels; ++ch)
            buffer.setSample (ch, i, valueAt (i));
    return buffer;
}

/** Full-scale square wave with a period of `period` samples (+1 for the first half, -1 for the second). */
juce::AudioBuffer<float> square (int channels, int samples, int period)
{
    return makeBuffer (channels, samples, [period] (int i) { return (i % period) < period / 2 ? 1.0f : -1.0f; });
}

/** Four beats of constant (DC) levels 0.1, 0.2, 0.3, 0.4: every beat of the file is distinguishable. */
juce::AudioBuffer<float> steps()
{
    return makeBuffer (1, 4 * samplesPerBeat,
                       [] (int i) { return 0.1f * static_cast<float> (i / samplesPerBeat + 1); });
}

std::vector<double> numbers (const json& array)
{
    return array.get<std::vector<double>>();
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string audio;
    std::string midi;

    Fixture()
    {
        call (dispatcher, "project.new");
        audio = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        midi = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        pumpMessageLoop();
    }

    /** Writes `buffer` as a 24-bit WAV named `name` in the temp folder. */
    juce::File writeSource (const juce::String& name, const juce::AudioBuffer<float>& buffer)
    {
        const auto file = testEngine.tempDir().file (name);
        REQUIRE (vibe::test::writeWav (file, buffer, rate, 24));
        return file;
    }

    json import (const juce::File& file, double start = 0.0)
    {
        auto clip = call (dispatcher, "clip.importAudio",
                          {{"trackId", audio}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
                        .at ("clip");
        pumpMessageLoop();
        return clip;
    }

    json run (std::string_view method, const json& params)
    {
        auto result = call (dispatcher, method, params);
        pumpMessageLoop();
        return result;
    }

    json peaks (const json& clip, double pointsPerBeat)
    {
        return call (dispatcher, "clip.getPeaks", {{"clipId", clip.at ("id")}, {"pointsPerBeat", pointsPerBeat}});
    }

    vibe::model::AudioPeakCache::Stats cacheStats() { return dispatcher.context().peakCache().stats(); }
};

/** Checks every bucket of every channel: min within `tolerance` of `low`, max within `tolerance` of `high`. */
void checkAllBuckets (const json& result, int channels, double low, double high, double tolerance)
{
    const auto points = result.at ("points").get<std::int64_t>();
    REQUIRE (result.at ("channels").size() == static_cast<std::size_t> (channels));
    for (const auto& channel : result.at ("channels"))
    {
        const auto minima = numbers (channel.at ("min"));
        const auto maxima = numbers (channel.at ("max"));
        REQUIRE (minima.size() == static_cast<std::size_t> (points));
        REQUIRE (maxima.size() == static_cast<std::size_t> (points));
        for (std::size_t i = 0; i < minima.size(); ++i)
        {
            INFO ("bucket " << i);
            CHECK (std::abs (minima[i] - low) <= tolerance);
            CHECK (std::abs (maxima[i] - high) <= tolerance);
        }
    }
}
} // namespace

TEST_CASE ("T-023 AC1 full-scale square wave gives +-1.0 peaks in every bucket", "[commands][audio][peaks]")
{
    Fixture f;

    SECTION ("stereo 24-bit WAV, 100 Hz, 4 and 32 points per beat")
    {
        const auto clip = f.import (f.writeSource ("square-100hz.wav", square (2, 2 * samplesPerBeat, 480)));
        for (const double pointsPerBeat : {4.0, 32.0})
        {
            INFO ("pointsPerBeat " << pointsPerBeat);
            const auto result = f.peaks (clip, pointsPerBeat);
            CHECK (result.at ("points").get<std::int64_t>() == static_cast<std::int64_t> (2 * pointsPerBeat));
            checkAllBuckets (result, 2, -1.0, 1.0, 0.01);
        }
    }

    SECTION ("mono 16-bit FLAC, 1 kHz, 256 points per beat")
    {
        const auto file = f.testEngine.tempDir().file ("square-1khz.flac");
        juce::FlacAudioFormat flac;
        REQUIRE (vibe::test::writeAudioFile (flac, file, square (1, samplesPerBeat, 48), rate));
        const auto result = f.peaks (f.import (file), 256.0);
        CHECK (result.at ("points").get<std::int64_t>() == 256);
        checkAllBuckets (result, 1, -1.0, 1.0, 0.01);
    }
}

TEST_CASE ("T-023 AC1 silent file gives 0 in every bucket", "[commands][audio][peaks]")
{
    Fixture f;
    const auto silent =
        f.import (f.writeSource ("zeros.wav", makeBuffer (2, 3 * samplesPerBeat, [] (int) { return 0.0f; })));

    const auto result = f.peaks (silent, 16.0);
    CHECK (result.at ("points").get<std::int64_t>() == 48);
    checkAllBuckets (result, 2, 0.0, 0.0, 0.0);
}

TEST_CASE ("T-023 AC2 number of points is ceil(clip length in beats x pointsPerBeat)", "[commands][audio][peaks]")
{
    Fixture f;
    // 1.5 beats (0.75 s) so fractional products occur.
    const auto clip = f.import (f.writeSource ("steps.wav", makeBuffer (1, 36000, [] (int) { return 0.5f; })));
    REQUIRE (juce::exactlyEqual (clip.at ("length").get<double>(), 1.5));

    const auto check = [&f] (const json& c, double pointsPerBeat)
    {
        const auto length = c.at ("length").get<double>();
        const auto expected = static_cast<std::int64_t> (std::ceil (length * pointsPerBeat));
        INFO ("length " << length << " pointsPerBeat " << pointsPerBeat);
        const auto result = f.peaks (c, pointsPerBeat);
        CHECK (result.at ("points").get<std::int64_t>() == expected);
        CHECK (juce::exactlyEqual (result.at ("pointsPerBeat").get<double>(), pointsPerBeat));
        CHECK (result.at ("clipId") == c.at ("id"));
        for (const auto& channel : result.at ("channels"))
        {
            CHECK (channel.at ("min").size() == static_cast<std::size_t> (expected));
            CHECK (channel.at ("max").size() == static_cast<std::size_t> (expected));
        }
        return result;
    };

    check (clip, 1.0);  // ceil(1.5) = 2
    check (clip, 3.0);  // 4.5 -> 5
    check (clip, 4.0);  // 6
    check (clip, 0.25); // 0.375 -> 1
    check (clip, 0.1);  // 0.15 -> 1
    check (clip, 1000.0);

    // A shorter clip (resize) has fewer points; the last, partial bucket still has the clip's level.
    const auto resized = f.run ("clip.resize", {{"clipId", clip.at ("id")}, {"length", 1.3}}).at ("clip");
    const auto result = check (resized, 3.0); // 3.9 -> 4
    CHECK (juce::exactlyEqual (numbers (result.at ("channels").at (0).at ("max")).back(), 0.5));

    // Errors: pointsPerBeat out of range, too many points, MIDI clip, unknown clip.
    expectError (f.dispatcher, "clip.getPeaks", {{"clipId", clip.at ("id")}, {"pointsPerBeat", 0}},
                 ErrorCode::invalidParams, "params.pointsPerBeat");
    expectError (f.dispatcher, "clip.getPeaks", {{"clipId", clip.at ("id")}, {"pointsPerBeat", 2000}},
                 ErrorCode::invalidParams, "params.pointsPerBeat");
    const auto longClip =
        f.import (f.writeSource ("long.wav", makeBuffer (1, 70 * samplesPerBeat, [] (int) { return 0.0f; })), 4.0);
    expectError (f.dispatcher, "clip.getPeaks", {{"clipId", longClip.at ("id")}, {"pointsPerBeat", 1000}},
                 ErrorCode::invalidParams, "params.pointsPerBeat");
    const auto midiClip =
        call (f.dispatcher, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 4}}).at ("clip");
    pumpMessageLoop();
    expectError (f.dispatcher, "clip.getPeaks", {{"clipId", midiClip.at ("id")}, {"pointsPerBeat", 4}},
                 ErrorCode::invalidParams, "params.clipId");
    expectError (f.dispatcher, "clip.getPeaks", {{"clipId", "nope"}, {"pointsPerBeat", 4}}, ErrorCode::clipNotFound);
}

TEST_CASE ("T-219 AC2 clip.getPeaks with loopOnly gives one whole pass of the loop",
           "[commands][audio][peaks][clip-loop]")
{
    Fixture f;
    const auto clip = f.import (f.writeSource ("steps.wav", steps())); // levels 0.1, 0.2, 0.3, 0.4, a beat each
    const auto id = clip.at ("id");
    const auto loopPeaks = [&] (double pointsPerBeat)
    { return f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", pointsPerBeat}, {"loopOnly", true}}); };
    const auto checkLevels = [] (const json& result, const std::vector<double>& expected)
    {
        CHECK (result.at ("points").get<std::size_t>() == expected.size());
        const auto maxima = numbers (result.at ("channels").at (0).at ("max"));
        REQUIRE (maxima.size() == expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i)
        {
            INFO ("bucket " << i);
            CHECK (std::abs (maxima[i] - expected[i]) < 1.0e-3);
        }
    };

    expectError (f.dispatcher, "clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 1}, {"loopOnly", true}},
                 ErrorCode::invalidParams, "params.loopOnly");

    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 1}, {"loopLength", 2}});
    checkLevels (loopPeaks (1), {0.2, 0.3});
    checkLevels (loopPeaks (2), {0.2, 0.2, 0.3, 0.3});

    // Neither the length of the clip (far more than 65536 points) nor where it starts in the loop matters.
    f.run ("clip.resize", {{"clipId", id}, {"length", 20000}});
    f.run ("clip.setStart", {{"clipId", id}, {"start", 0.5}});
    REQUIRE (f.run ("project.get", json::object()).at ("tracks")[0].at ("clips")[0].at ("loop").at ("offset") == 1.5);
    checkLevels (loopPeaks (4), {0.2, 0.2, 0.2, 0.2, 0.3, 0.3, 0.3, 0.3});

    // Clip gain is applied, and the part of the loop after the end of the file is silent.
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 3}, {"loopLength", 2.5}});
    f.run ("clip.setGain", {{"clipId", id}, {"gainDb", -20}});
    checkLevels (loopPeaks (1), {0.04, 0.0, 0.0});
}

TEST_CASE ("T-120 AC2 clip.getPeaks of a looped clip covers the whole clip", "[commands][audio][peaks][clip-loop]")
{
    Fixture f;
    const auto clip = f.import (f.writeSource ("steps.wav", steps())); // levels 0.1, 0.2, 0.3, 0.4, a beat each
    const auto id = clip.at ("id");
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 1}, {"loopLength", 2}}); // 0.2, 0.3
    f.run ("clip.resize", {{"clipId", id}, {"length", 7.5}});
    f.run ("clip.setStart", {{"clipId", id}, {"start", 1}}); // starts at the loop start, 6.5 beats long
    const auto check = [&] (double pointsPerBeat, const std::vector<double>& lows, const std::vector<double>& highs)
    {
        const auto result = f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", pointsPerBeat}});
        CHECK (result.at ("points").get<std::size_t>() == highs.size());
        const auto minima = numbers (result.at ("channels").at (0).at ("min"));
        const auto maxima = numbers (result.at ("channels").at (0).at ("max"));
        REQUIRE (maxima.size() == highs.size());
        REQUIRE (minima.size() == highs.size());
        for (std::size_t i = 0; i < highs.size(); ++i)
        {
            INFO ("bucket " << i << " at " << pointsPerBeat << " points per beat");
            CHECK (std::abs (minima[i] - lows[i]) < 1.0e-3);
            CHECK (std::abs (maxima[i] - highs[i]) < 1.0e-3);
        }
    };

    check (1, {0.2, 0.3, 0.2, 0.3, 0.2, 0.3, 0.2}, {0.2, 0.3, 0.2, 0.3, 0.2, 0.3, 0.2});
    // Buckets of 2/3 beats: the second and the last but one of each pass cover a boundary inside the loop.
    check (1.5, {0.2, 0.2, 0.3, 0.2, 0.2, 0.3, 0.2, 0.2, 0.3, 0.2}, {0.2, 0.3, 0.3, 0.2, 0.3, 0.3, 0.2, 0.3, 0.3, 0.2});
    // Buckets longer than the loop, and one point for everything.
    check (0.25, {0.2, 0.2}, {0.3, 0.3});
    check (0.1, {0.2}, {0.3});

    // Starting in the middle of the loop, buckets run over the end of a repeat.
    f.run ("clip.setStart", {{"clipId", id}, {"start", 2.5}}); // 1.5 beats into the loop, 5 beats long
    check (1, {0.2, 0.2, 0.2, 0.2, 0.2}, {0.3, 0.3, 0.3, 0.3, 0.3});
    check (2, {0.3, 0.2, 0.2, 0.3, 0.3, 0.2, 0.2, 0.3, 0.3, 0.2}, {0.3, 0.2, 0.2, 0.3, 0.3, 0.2, 0.2, 0.3, 0.3, 0.2});

    // The part of the loop after the end of the file is silent in every repeat.
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 3}, {"loopLength", 2}});
    f.run ("clip.setOffset", {{"clipId", id}, {"offset", 3}});
    check (1, {0.4, 0.0, 0.4, 0.0, 0.4}, {0.4, 0.0, 0.4, 0.0, 0.4});

    // Fades are not in the peaks; the limit counts the points of the whole clip.
    f.run ("clip.setFades", {{"clipId", id}, {"fadeIn", 2}});
    check (1, {0.4, 0.0, 0.4, 0.0, 0.4}, {0.4, 0.0, 0.4, 0.0, 0.4});
    f.run ("clip.resize", {{"clipId", id}, {"length", 70000}});
    expectError (f.dispatcher, "clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 1}}, ErrorCode::invalidParams,
                 "params.pointsPerBeat");
    CHECK (f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 0.5}}).at ("points") == 35000);
}

TEST_CASE ("T-023 AC2 peaks respect clip offset", "[commands][audio][peaks]")
{
    Fixture f;
    const auto clip = f.import (f.writeSource ("steps.wav", steps()));
    const auto id = clip.at ("id");

    // No offset: one point per beat shows the four levels.
    auto result = f.peaks (clip, 1.0);
    REQUIRE (result.at ("points").get<std::int64_t>() == 4);
    const std::vector<double> levels{0.1, 0.2, 0.3, 0.4};
    for (std::size_t i = 0; i < levels.size(); ++i)
    {
        CHECK (std::abs (numbers (result.at ("channels").at (0).at ("min"))[i] - levels[i]) < 1.0e-4);
        CHECK (std::abs (numbers (result.at ("channels").at (0).at ("max"))[i] - levels[i]) < 1.0e-4);
    }

    // Offset 1 beat: the clip (shortened to 3 beats) starts at the second level.
    auto moved = f.run ("clip.setOffset", {{"clipId", id}, {"offset", 1.0}}).at ("clip");
    REQUIRE (juce::exactlyEqual (moved.at ("length").get<double>(), 3.0));
    result = f.peaks (moved, 1.0);
    REQUIRE (result.at ("points").get<std::int64_t>() == 3);
    for (std::size_t i = 0; i < 3; ++i)
    {
        CHECK (std::abs (numbers (result.at ("channels").at (0).at ("min"))[i] - levels[i + 1]) < 1.0e-4);
        CHECK (std::abs (numbers (result.at ("channels").at (0).at ("max"))[i] - levels[i + 1]) < 1.0e-4);
    }

    // Offset 0.5 beats: each one-beat bucket straddles two levels.
    f.run ("clip.resize", {{"clipId", id}, {"length", 3.0}});
    moved = f.run ("clip.setOffset", {{"clipId", id}, {"offset", 0.5}}).at ("clip");
    REQUIRE (juce::exactlyEqual (moved.at ("length").get<double>(), 3.0));
    result = f.peaks (moved, 1.0);
    REQUIRE (result.at ("points").get<std::int64_t>() == 3);
    for (std::size_t i = 0; i < 3; ++i)
    {
        INFO ("bucket " << i);
        CHECK (std::abs (numbers (result.at ("channels").at (0).at ("min"))[i] - levels[i]) < 1.0e-4);
        CHECK (std::abs (numbers (result.at ("channels").at (0).at ("max"))[i] - levels[i + 1]) < 1.0e-4);
    }
}

TEST_CASE ("T-023 AC2 peaks respect clip gain", "[commands][audio][peaks]")
{
    Fixture f;
    const auto clip = f.import (f.writeSource ("square.wav", square (2, 2 * samplesPerBeat, 480)));
    const auto id = clip.at ("id");

    for (const double gainDb : {-6.0, 6.0, -70.0})
    {
        INFO ("gainDb " << gainDb);
        f.run ("clip.setGain", {{"clipId", id}, {"gainDb", gainDb}});
        const auto gain = std::pow (10.0, gainDb / 20.0);
        checkAllBuckets (f.peaks (clip, 4.0), 2, -gain, gain, 1.0e-4);
    }
}

TEST_CASE ("T-023 AC3 a second call for the same file does not re-read it", "[commands][audio][peaks]")
{
    Fixture f;
    const auto file = f.writeSource ("square.wav", square (1, 2 * samplesPerBeat, 480));
    const auto clip = f.import (file);
    REQUIRE (f.cacheStats().fileReads == 0);
    REQUIRE (f.cacheStats().hits == 0);

    const auto first = f.peaks (clip, 8.0);
    CHECK (f.cacheStats().fileReads == 1);
    CHECK (f.cacheStats().hits == 0);

    const auto second = f.peaks (clip, 8.0);
    CHECK (f.cacheStats().fileReads == 1);
    CHECK (f.cacheStats().hits == 1);
    CHECK (second == first);

    // Other resolutions and another clip of the same stored file use the same cached summary.
    f.peaks (clip, 2.0);
    const auto copy = f.run ("clip.duplicate", {{"clipId", clip.at ("id")}}).at ("clip");
    CHECK (copy.at ("audioFile") == clip.at ("audioFile"));
    f.peaks (copy, 8.0);
    CHECK (f.cacheStats().fileReads == 1);
    CHECK (f.cacheStats().hits == 3);

    // A different file is read once.
    const auto other = f.import (f.writeSource ("steps.wav", steps()), 8.0);
    f.peaks (other, 1.0);
    f.peaks (other, 1.0);
    CHECK (f.cacheStats().fileReads == 2);
    CHECK (f.cacheStats().hits == 4);
    CHECK (f.dispatcher.context().peakCache().size() == 2);

    // A query adds no undo step and does not change the project.
    const auto before = call (f.dispatcher, "project.get");
    const auto undoSteps = f.dispatcher.context().project()->undoManager().getUndoDescriptions().size();
    f.peaks (clip, 4.0);
    CHECK (call (f.dispatcher, "project.get") == before);
    CHECK (f.dispatcher.context().project()->undoManager().getUndoDescriptions().size() == undoSteps);
}

TEST_CASE ("T-023 peak cache re-reads a changed file and stays within its byte budget", "[audio][peaks]")
{
    vibe::test::TestEngine testEngine; // message thread + temp folder
    const auto a = testEngine.tempDir().file ("a.wav");
    const auto b = testEngine.tempDir().file ("b.wav");
    REQUIRE (vibe::test::writeWav (a, square (1, samplesPerBeat, 480), rate, 16));
    REQUIRE (vibe::test::writeWav (b, square (2, samplesPerBeat, 480), rate, 16));

    // Summaries: a = 375 blocks x 1 channel x 8 bytes = 3000, b = 6000 bytes. A budget of 8000 cannot hold both,
    // so reading b evicts a.
    vibe::model::AudioPeakCache cache (8000);
    REQUIRE (std::holds_alternative<std::shared_ptr<const vibe::model::PeakSummary>> (cache.get (a)));
    REQUIRE (std::holds_alternative<std::shared_ptr<const vibe::model::PeakSummary>> (cache.get (a)));
    CHECK (cache.stats().fileReads == 1);
    CHECK (cache.stats().hits == 1);
    REQUIRE (std::holds_alternative<std::shared_ptr<const vibe::model::PeakSummary>> (cache.get (b)));
    CHECK (cache.size() == 1);
    CHECK (cache.stats().fileReads == 2);

    // A changed file (other size) is read again.
    REQUIRE (vibe::test::writeWav (b, square (2, 2 * samplesPerBeat, 480), rate, 16));
    const auto changed = cache.get (b);
    REQUIRE (std::holds_alternative<std::shared_ptr<const vibe::model::PeakSummary>> (changed));
    CHECK (cache.stats().fileReads == 3);
    CHECK (std::get<std::shared_ptr<const vibe::model::PeakSummary>> (changed)->lengthInSamples == 2 * samplesPerBeat);

    // A missing file is a failure, not a cached entry.
    const auto missing = cache.get (testEngine.tempDir().file ("missing.wav"));
    CHECK (std::holds_alternative<vibe::model::AudioFileFailure> (missing));
}
