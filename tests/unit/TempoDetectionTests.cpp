// T-133: tempo and beats of recordings (analysis.detectTempo); docs/decisions/T-133.md.
// AC2: the BPM of generated drum loops at 5 tempos within 1 %, low confidence for noise and pads.
// AC4: beat times within 20 ms of the real beats of a recording that drifts, and the drift.
// Also: the detected tempo as the default sourceBpm of clip.setWarp, the command's errors, the engine's cache.
// RpcServerTests.cpp: other clients' commands during a detection.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/TempoDetection.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/TempoDetections.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::analysis::TempoDetection;
using vibe::commands::ErrorCode;

namespace
{
constexpr double twoPi = juce::MathConstants<double>::twoPi;

enum class Drum
{
    kick,
    snare,
    hat,
    openHat,
};

/** A hit and its place in a bar of four beats. */
struct Hit
{
    double beat;
    Drum drum;
};
using Pattern = std::vector<Hit>;

/** Eighths on the hi-hat, kick on 1, 3 and before 4, snare on 2 and 4. */
Pattern rock()
{
    Pattern pattern{{0, Drum::kick}, {2, Drum::kick}, {2.5, Drum::kick}, {1, Drum::snare}, {3, Drum::snare}};
    for (int i = 0; i < 8; ++i)
        pattern.push_back ({i * 0.5, Drum::hat});
    return pattern;
}

/** Four on the floor with an open hi-hat between the beats. */
Pattern house()
{
    Pattern pattern{{1, Drum::snare}, {3, Drum::snare}};
    for (int i = 0; i < 4; ++i)
    {
        pattern.push_back ({static_cast<double> (i), Drum::kick});
        pattern.push_back ({i + 0.5, Drum::openHat});
    }
    return pattern;
}

/** A shuffle: triplets without the middle one. */
Pattern shuffle()
{
    Pattern pattern{{0, Drum::kick}, {5.0 / 3.0, Drum::kick}, {2, Drum::kick}, {1, Drum::snare}, {3, Drum::snare}};
    for (int i = 0; i < 4; ++i)
    {
        pattern.push_back ({static_cast<double> (i), Drum::hat});
        pattern.push_back ({i + 2.0 / 3.0, Drum::hat});
    }
    return pattern;
}

/** `pattern` with hi-hats every `step` beats. */
Pattern withHats (Pattern pattern, double step)
{
    for (double beat = 0.0; beat < 3.999; beat += step)
        pattern.push_back ({beat, Drum::hat});
    return pattern;
}

struct NamedPattern
{
    const char* name;
    Pattern pattern;
};

/** Patterns with which the constants of the detection were chosen. */
std::vector<NamedPattern> knownPatterns()
{
    const auto k = Drum::kick, s = Drum::snare;
    return {{"rock", rock()},
            {"house", house()},
            {"shuffle", shuffle()},
            {"sixteenths", withHats ({{0, k}, {0.75, k}, {2.5, k}, {1, s}, {3, s}}, 0.25)},
            {"half time", withHats ({{0, k}, {2, s}}, 0.5)},
            {"breakbeat", // its beats are off the grid: the kicks and snares around them are louder
             withHats ({{0, k}, {0.5, k}, {2.5, k}, {1, s}, {1.75, s}, {2.25, s}, {3, s}, {3.75, s}}, 0.5)}};
}

/** The scale of the confidence (clearPeriodicity) was changed when the results of these were known, so they are no
    independent check of it; newPatterns() are. */
std::vector<NamedPattern> otherPatterns()
{
    const auto k = Drum::kick, s = Drum::snare;
    return {{"amen",
             withHats ({{0, k}, {0.5, k}, {2.5, k}, {2.75, k}, {1, s}, {1.75, s}, {2.25, s}, {3, s}, {3.75, s}}, 0.5)},
            {"dembow", withHats ({{0, k}, {1, k}, {2, k}, {3, k}, {0.75, s}, {1.5, s}, {2.75, s}, {3.5, s}}, 0.5)},
            {"motown", withHats ({{0, s}, {1, s}, {2, s}, {3, s}, {0, k}, {1.5, k}, {2, k}}, 0.5)},
            {"disco", withHats ({{0, k}, {1, k}, {2, k}, {3, k}, {1, s}, {3, s}, {0.5, Drum::openHat}}, 0.25)},
            {"trap", withHats ({{0, k}, {1.75, k}, {2.5, k}, {2, s}}, 0.25)},
            {"clicks", withHats ({}, 1.0)}};
}

/** Syncopated patterns, written after the scale of the confidence was chosen and before their results were known. Do
    not tune the detection to them: write others if it must be tuned. */
std::vector<NamedPattern> newPatterns()
{
    const auto k = Drum::kick, s = Drum::snare, o = Drum::openHat;
    return {
        {"tresillo", withHats ({{0, k}, {1.5, k}, {3, k}, {1, s}, {3, s}}, 0.5)},
        {"son clave", withHats ({{0, k}, {2, k}, {0, s}, {0.75, s}, {1.5, s}, {2.5, s}, {3, s}}, 0.5)},
        {"baiao", withHats ({{0, k}, {0.75, k}, {2, k}, {2.75, k}, {1, s}, {3, s}}, 0.25)},
        {"new jack", withHats ({{0, k}, {1.75, k}, {2.5, k}, {1, s}, {3, s}, {3.67, s}}, 1.0 / 3.0)},
        {"ballad", withHats ({{0, k}, {1.5, k}, {2, s}}, 0.5)},
        {"off-beat", {{0, k}, {2, k}, {0.5, o}, {1.5, o}, {2.5, o}, {3.5, o}, {1, s}, {3, s}}},
        {"footwork", withHats ({{0, k}, {0.75, k}, {1.5, k}, {2.25, k}, {3, k}, {3, s}}, 0.5)},
        {"bare syncopated", {{0, k}, {0.75, k}, {1.5, k}, {2.5, k}, {1, s}, {3, s}}},
    };
}

class Drummer
{
public:
    Drummer (double seconds, double sampleRate, int channels)
        : rate (sampleRate)
        , buffer (channels, static_cast<int> (std::llround (seconds * sampleRate)))
    {
        buffer.clear();
    }

    /** Between -1 and 1. */
    double random() { return randomNumbers.nextDouble() * 2.0 - 1.0; }

    void play (double seconds, Drum drum, double gain)
    {
        const auto start = static_cast<int> (std::llround (seconds * rate));
        const auto length = static_cast<int> (rate * (drum == Drum::hat ? 0.05 : 0.25));
        double phase = 0.0;
        for (int i = 0; i < length && start + i < buffer.getNumSamples(); ++i)
        {
            const auto t = i / rate;
            double value = 0.0;
            if (drum == Drum::kick)
            {
                phase += twoPi * (50.0 + 110.0 * std::exp (-30.0 * t)) / rate;
                value = 0.8 * std::sin (phase) * std::exp (-14.0 * t);
            }
            else if (drum == Drum::snare)
                value = (0.35 * random() + 0.25 * std::sin (1194.0 * t)) * std::exp (-24.0 * t);
            else
                value = 0.15 * random() * std::exp ((drum == Drum::hat ? -90.0 : -12.0) * t);
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.addSample (ch, start + i, static_cast<float> (0.7 * gain * value));
        }
    }

    const double rate;
    juce::AudioBuffer<float> buffer;

private:
    juce::Random randomNumbers{133};
};

juce::AudioBuffer<float> drumLoop (const Pattern& pattern, double bpm, int bars, double rate = 48000.0,
                                   int channels = 1)
{
    Drummer drummer (bars * 240.0 / bpm, rate, channels);
    for (int bar = 0; bar < bars; ++bar)
        for (const auto& hit : pattern)
            drummer.play ((bar * 4 + hit.beat) * 60.0 / bpm, hit.drum, 1.0 + 0.2 * drummer.random());
    return std::move (drummer.buffer);
}

/** Drums that somebody played: the tempo swings slowly around `bpm` by +-`drift`, every hit is up to 5 ms off, with
    fills without a kick and some noise. */
struct Recording
{
    juce::AudioBuffer<float> audio;
    std::vector<double> beats; ///< the real ones, all with a hit
};
Recording driftingRecording (double seconds, double bpm, double drift, double rate)
{
    std::vector<double> times;
    for (double time = 0.7; time < seconds + 2.0;)
    {
        times.push_back (time);
        time += 60.0 / (bpm * (1.0 + drift * std::sin (twoPi * time / 170.0)));
    }
    Drummer drummer (seconds, rate, 1);
    Recording result;
    for (std::size_t i = 0; times[i] < seconds - 0.5; ++i)
    {
        result.beats.push_back (times[i]);
        for (const auto& hit : rock())
            if (static_cast<std::size_t> (hit.beat) == i % 4 && !(i % 32 >= 28 && hit.drum == Drum::kick))
                drummer.play (times[i] + (hit.beat - std::floor (hit.beat)) * (times[i + 1] - times[i]) +
                                  0.005 * drummer.random(),
                              hit.drum, 1.0 + 0.3 * drummer.random());
    }
    for (int i = 0; i < drummer.buffer.getNumSamples(); ++i)
        drummer.buffer.addSample (0, i, static_cast<float> (0.002 * drummer.random()));
    result.audio = std::move (drummer.buffer);
    return result;
}

juce::AudioBuffer<float> generated (double seconds, const std::function<double (double)>& value)
{
    juce::AudioBuffer<float> buffer (1, static_cast<int> (seconds * 48000.0));
    for (int i = 0; i < buffer.getNumSamples(); ++i)
        buffer.setSample (0, i, static_cast<float> (value (i / 48000.0)));
    return buffer;
}

TempoDetection detect (const juce::AudioBuffer<float>& buffer, double rate = 48000.0)
{
    vibe::analysis::OnsetAnalyser analyser (rate, buffer.getNumChannels());
    analyser.process (buffer.getArrayOfReadPointers(), buffer.getNumSamples());
    return vibe::analysis::detectTempo (analyser.finish());
}

/** Largest distance in ms from each expected beat to the closest one found. */
double worstBeatErrorMs (const std::vector<double>& found, const std::vector<double>& expected)
{
    double worst = 0.0;
    for (const auto beat : expected)
    {
        double closest = 1.0e9;
        for (const auto candidate : found)
            closest = std::min (closest, std::abs (candidate - beat));
        worst = std::max (worst, closest * 1000.0);
    }
    return worst;
}

bool isTempo (double found, double expected)
{
    return std::abs (found / expected - 1.0) < 0.01;
}

bool isTempoOrOctave (double found, double expected)
{
    return isTempo (found, expected) || isTempo (found, 0.5 * expected) || isTempo (found, 2.0 * expected);
}

/** How the detection does with loops of `patterns`. */
struct Score
{
    int loops = 0;
    int right = 0;      ///< bpm is the tempo
    int listed = 0;     ///< bpm or an alternative is the tempo
    int reliable = 0;   ///< with a confidence from reliableConfidence on
    std::string broken; ///< reliable ones whose tempo is neither bpm nor an alternative
};
Score scoreOf (const std::vector<NamedPattern>& patterns, const std::vector<double>& tempos,
               const std::vector<int>& lengths = {2, 4})
{
    Score score;
    for (const auto& [name, pattern] : patterns)
        for (const auto bpm : tempos)
            for (const auto bars : lengths)
            {
                const auto found = detect (drumLoop (pattern, bpm, bars));
                const bool right = isTempo (found.bpm, bpm);
                const bool listed =
                    right || std::any_of (found.alternatives.begin(), found.alternatives.end(),
                                          [bpm = bpm] (const auto& other) { return isTempo (other.bpm, bpm); });
                const bool reliable = found.confidence >= vibe::analysis::reliableConfidence;
                ++score.loops;
                score.right += right ? 1 : 0;
                score.listed += listed ? 1 : 0;
                score.reliable += reliable ? 1 : 0;
                if (reliable && !(listed && isTempoOrOctave (found.bpm, bpm)))
                    score.broken += std::string (name) + " " + std::to_string (bpm) + " BPM, " + std::to_string (bars) +
                                    " bars: " + std::to_string (found.bpm) + "; ";
            }
    return score;
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    json fails (const json& params, ErrorCode code)
    {
        const auto result = dispatcher.dispatch ("analysis.detectTempo", params);
        INFO (params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        return result.error().data;
    }

    std::string write (const char* name, const juce::AudioBuffer<float>& buffer, double rate = 48000.0)
    {
        const auto file = testEngine.tempDir().file (name);
        REQUIRE (vibe::test::writeWav (file, buffer, rate, 24));
        return file.getFullPathName().toStdString();
    }

    /** A new project with an audio clip of `path`; returns the clip's id. */
    std::string clipOf (const std::string& path, double tempo)
    {
        run ("project.new", {{"tempoBpm", tempo}});
        const auto track = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
        return run ("clip.importAudio", {{"trackId", track}, {"filePath", path}, {"start", 0}})
            .at ("clip")
            .at ("id")
            .get<std::string>();
    }

    double defaultSourceBpm (const std::string& path, double tempo)
    {
        const auto id = clipOf (path, tempo);
        return run ("clip.setWarp", {{"clipId", id}, {"enabled", true}})
            .at ("clip")
            .at ("warp")
            .at ("sourceBpm")
            .get<double>();
    }
};
} // namespace

TEST_CASE ("T-133 AC2 the tempo of drum loops is found within 1 %", "[tempo]")
{
    const auto bpm = GENERATE (88.0, 97.5, 112.0, 128.0, 150.0);
    const auto pattern = GENERATE (rock(), house(), shuffle());
    const auto [rate, channels] = GENERATE (std::pair{48000.0, 1}, std::pair{44100.0, 2});
    const auto found = detect (drumLoop (pattern, bpm, 4, rate, channels), rate);
    CAPTURE (bpm, pattern.size(), pattern[1].beat, rate, found.bpm, found.confidence);
    CHECK (std::abs (found.bpm / bpm - 1.0) < 0.01);
    CHECK (found.confidence >= vibe::analysis::reliableConfidence); // noise and pads: below 0.2
    CHECK (found.driftPercent() < 1.0);
    std::vector<double> beats;
    for (int i = 0; i < 16; ++i)
        beats.push_back (i * 60.0 / bpm);
    CHECK (found.beats.size() == beats.size());
    CHECK (worstBeatErrorMs (found.beats, beats) < 10.0);
}

TEST_CASE ("T-133 AC2 a reliable tempo from 60 to 180 BPM is right, or its half or double is, and is listed", "[tempo]")
{
    const std::vector<double> tempos{60, 75, 85, 88, 90, 105, 120, 135, 150, 160, 174, 180};
    const auto known = scoreOf (knownPatterns(), tempos);
    CAPTURE (known.loops, known.right, known.listed, known.reliable);
    CHECK (known.broken == "");
    CHECK (known.right >= known.loops / 2);
    CHECK (known.listed >= known.loops * 3 / 4);
    CHECK (known.reliable >= known.loops / 2);

    const auto other = scoreOf (otherPatterns(), {63.7, 77.3, 91.1, 103.7, 126.4, 143.9, 162.6, 178.2});
    CAPTURE (other.loops, other.right, other.listed, other.reliable);
    CHECK (other.broken == "");
    CHECK (other.right >= other.loops / 2);
    CHECK (other.listed >= other.loops * 3 / 4);
    CHECK (other.reliable >= other.loops / 2);
}

TEST_CASE ("T-133 AC2 a reliable tempo of a short syncopated loop is right, or its half or double is", "[tempo]")
{
    const std::vector<double> tempos{66.4, 81.7, 94.3, 108.9, 121.6, 137.2, 153.8, 169.5, 171.0};
    const auto bar = scoreOf (newPatterns(), tempos, {1});
    CAPTURE (bar.loops, bar.right, bar.reliable);
    CHECK (bar.broken == "");
    CHECK (bar.reliable >= bar.loops / 4); // not by giving up on single bars
    const auto more = scoreOf (newPatterns(), tempos, {2, 4});
    CAPTURE (more.loops, more.right, more.reliable);
    CHECK (more.broken == "");
    CHECK (more.reliable >= more.loops / 2);
    CHECK (scoreOf (knownPatterns(), tempos, {1}).broken == "");
    CHECK (scoreOf (otherPatterns(), tempos, {1}).broken == "");
}

TEST_CASE ("T-133 AC2 a short file that is not cut to whole beats is not reliable", "[tempo]")
{
    auto loop = drumLoop (rock(), 120.0, 2);
    const auto cut = detect (loop);
    CHECK (cut.confidence >= vibe::analysis::reliableConfidence);
    loop.setSize (1, loop.getNumSamples() + 10000, true, true); // 0.42 beats of silence
    const auto tail = detect (loop);
    CHECK (tail.bpm == Approx (cut.bpm));
    CHECK (tail.confidence < vibe::analysis::reliableConfidence);
}

TEST_CASE ("T-133 AC2 simple loops at the ends of the range have their tempo among the results", "[tempo]")
{
    const auto bpm = GENERATE (60.0, 75.0, 85.0, 88.0, 90.0, 160.0, 174.0, 180.0);
    const auto bars = GENERATE (2, 4);
    const auto pattern = GENERATE (rock(), house(), shuffle());
    const auto found = detect (drumLoop (pattern, bpm, bars));
    CAPTURE (bpm, bars, pattern.size(), found.bpm, found.confidence);
    CHECK ((found.confidence < vibe::analysis::reliableConfidence || isTempoOrOctave (found.bpm, bpm)));
    CHECK ((isTempo (found.bpm, bpm) ||
            std::any_of (found.alternatives.begin(), found.alternatives.end(),
                         [bpm = bpm] (const auto& other) { return isTempo (other.bpm, bpm); })));
    for (const auto& other : found.alternatives)
    {
        CHECK (other.confidence <= found.confidence);
        CHECK (other.confidence >= 0.0);
    }
}

TEST_CASE ("T-133 AC2 one misplaced beat hardly changes the tempo, uneven beats are not reliable", "[tempo]")
{
    // Kicks on every beat, but the first one early.
    const auto kicks = [] (const std::vector<double>& beats)
    {
        Drummer drummer (9.0, 48000.0, 1);
        for (const auto beat : beats)
            drummer.play (beat * 0.5, Drum::kick, 1.0);
        return detect (drummer.buffer);
    };
    std::vector<double> beats{0.0};
    for (int i = 1; i < 16; ++i)
        beats.push_back (i + 0.15);
    CHECK (kicks (beats).bpm == Approx (120.0).epsilon (0.005));

    juce::Random random (7);
    std::vector<double> uneven;
    for (int i = 0; i < 16; ++i)
        uneven.push_back (i + 0.35 * random.nextDouble());
    CHECK (kicks (uneven).confidence < vibe::analysis::reliableConfidence);
}

TEST_CASE ("T-133 a cancelled detection ends without a result", "[tempo]")
{
    vibe::analysis::OnsetAnalyser analyser (48000.0, 1);
    const auto loop = drumLoop (rock(), 120.0, 2);
    analyser.process (loop.getArrayOfReadPointers(), loop.getNumSamples());
    const std::atomic<bool> cancel{true};
    CHECK (vibe::analysis::detectTempo (analyser.finish(), &cancel).beats.empty());
}

TEST_CASE ("T-133 AC2 noise, pads and single sounds have a low confidence", "[tempo]")
{
    const auto seconds = GENERATE (2.0, 8.0, 30.0);
    juce::Random random (133);
    const auto noise = [&random] { return random.nextDouble() * 2.0 - 1.0; };
    const auto saw = [] (double t, double frequency) { return std::fmod (t * frequency, 1.0) - 0.5; };
    const auto confidence = [seconds] (const std::function<double (double)>& value)
    { return detect (generated (seconds, value)).confidence; };

    CHECK (confidence ([&] (double) { return 0.3 * noise(); }) < 0.2);
    double low = 0.0;
    CHECK (confidence ([&] (double) { return 3.0 * (low = (low + 0.02 * noise()) / 1.02); }) < 0.2); // low noise
    // Chords of 4 s that fade in and out into each other.
    const auto chord = [&] (double t, int index)
    {
        const auto since = t - 4.0 * index;
        const auto level = std::clamp (std::min (since, 5.0 - since), 0.0, 1.0);
        double value = 0.0;
        for (const auto frequency : {220.0, 221.5, 277.0, 330.0, 440.0})
            value += 0.08 * level * saw (t, frequency * (1.0 + 0.12 * (index % 3)));
        return value;
    };
    CHECK (confidence (
               [&] (double t)
               {
                   const auto index = static_cast<int> (t / 4.0);
                   return chord (t, index) + (index > 0 ? chord (t, index - 1) : 0.0);
               }) < 0.2);
    CHECK (confidence ([&] (double t) { return 0.2 * (saw (t, 110.0) + saw (t, 110.7) + saw (t, 220.3)); }) < 0.2);
    CHECK (confidence ([] (double t) { return 0.4 * std::sin (twoPi * 440.0 * t); }) < 0.2);
    CHECK (confidence ([] (double) { return 0.0; }) <= 0.0);

    Drummer once (seconds, 48000.0, 1);
    once.play (0.0, Drum::kick, 1.0);
    CHECK (detect (once.buffer).confidence < 0.2);
}

TEST_CASE ("T-133 AC4 the beats of a drifting recording are found within 20 ms, and its drift", "[tempo]")
{
    const auto [bpm, drift] = GENERATE (std::pair{104.0, 0.03}, std::pair{92.0, 0.05});
    CAPTURE (bpm, drift);
    Fixture f;
    const auto recording = driftingRecording (283.0, bpm, drift, 44100.0); // 4:43, as in the PM's test
    const auto result = f.run ("analysis.detectTempo", {{"filePath", f.write ("live.wav", recording.audio, 44100.0)}});
    const auto beats = result.at ("beats").get<std::vector<double>>();
    const auto worst = worstBeatErrorMs (beats, recording.beats);
    CAPTURE (worst, beats.size(), recording.beats.size());
    CHECK (worst < 20.0);
    CHECK (worstBeatErrorMs (recording.beats, beats) < 20.0); // and none that is not real
    CHECK (beats.size() == recording.beats.size());
    CHECK (std::is_sorted (beats.begin(), beats.end()));

    CHECK (result.at ("confidence").get<double>() >= 0.5);
    const auto average =
        60.0 * static_cast<double> (recording.beats.size() - 1) / (recording.beats.back() - recording.beats.front());
    CHECK (result.at ("bpm").get<double>() == Approx (average).epsilon (0.002));
    CHECK (result.at ("drift").at ("slowestBpm").get<double>() == Approx (bpm * (1.0 - drift)).epsilon (0.01));
    CHECK (result.at ("drift").at ("fastestBpm").get<double>() == Approx (bpm * (1.0 + drift)).epsilon (0.01));
    CHECK (result.at ("drift").at ("percent").get<double>() == Approx (200.0 * drift).margin (1.0));
}

TEST_CASE ("T-133 the audio may start late, change its level and be out of phase", "[tempo]")
{
    const auto loop = drumLoop (rock(), 120.0, 8, 48000.0, 2);
    juce::AudioBuffer<float> buffer (2, loop.getNumSamples() + 2 * 96000);
    buffer.clear();
    for (int ch = 0; ch < 2; ++ch)
        buffer.copyFrom (ch, 96000, loop, ch, 0, loop.getNumSamples());
    buffer.applyGain (1, 0, buffer.getNumSamples(), -1.0f);
    buffer.applyGainRamp (96000, loop.getNumSamples(), 0.02f, 1.0f);
    buffer.setSample (0, 1000, std::numeric_limits<float>::quiet_NaN());
    const auto found = detect (buffer);
    CHECK (found.bpm == Approx (120.0));
    CHECK (found.confidence >= vibe::analysis::reliableConfidence);
    REQUIRE (found.beats.size() == 32); // none in the silence
    CHECK (found.beats.front() == Approx (2.0).margin (0.01));
}

TEST_CASE ("T-133 AC2 clip.setWarp takes the detected tempo if it can be relied on", "[tempo][clip-warp]")
{
    Fixture f;
    const auto loop = f.write ("loop.wav", drumLoop (rock(), 97.5, 4));
    CHECK (f.defaultSourceBpm (loop, 120.0) == Approx (97.5).epsilon (0.002));
    // The project's tempo fits as well as the detected one, or is half or double of it.
    CHECK (f.defaultSourceBpm (loop, 97.6) == Approx (97.6));
    CHECK (f.defaultSourceBpm (loop, 195.0) == Approx (195.0));
    CHECK (f.defaultSourceBpm (f.write ("sine.wav", vibe::test::sineBuffer (3.0, 440.0, 48000.0, 1)), 133.0) ==
           Approx (133.0));

    // A given or current tempo counts more than the detected one.
    const auto id = f.clipOf (loop, 120.0);
    f.run ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 60}});
    CHECK (f.run ("clip.setWarp", {{"clipId", id}, {"enabled", true}}).at ("clip").at ("warp").at ("sourceBpm") ==
           60.0);
}

TEST_CASE ("T-133 AC2 clip.setWarp takes the octave of the detected tempo that is closest to the project's",
           "[tempo][clip-warp]")
{
    Fixture f;
    const auto [bpm, bars] = GENERATE (std::pair{85.0, 2}, std::pair{85.0, 4}, std::pair{75.0, 4}, std::pair{174.0, 4});
    const auto loop = f.write ("loop.wav", drumLoop (rock(), bpm, bars));
    const auto found = f.run ("analysis.detectTempo", {{"filePath", loop}});
    CAPTURE (bpm, bars, found.at ("bpm").get<double>(), found.at ("alternatives").dump());
    REQUIRE (found.at ("confidence").get<double>() >= vibe::analysis::reliableConfidence);
    // Whichever octave was detected.
    CHECK (f.defaultSourceBpm (loop, bpm * 1.1) == Approx (bpm).epsilon (0.01));
    CHECK (f.defaultSourceBpm (loop, bpm * 0.9) == Approx (bpm).epsilon (0.01));
}

TEST_CASE ("T-133 clip.setWarp names the detected tempo if the clip gets too long for its place", "[tempo][clip-warp]")
{
    Fixture f;
    const auto loop = f.write ("loop.wav", drumLoop (rock(), 150.0, 2)); // 3.2 s, 6.4 beats at 120 BPM
    const auto id = f.clipOf (loop, 120.0);
    const auto track = f.run ("project.get").at ("tracks").at (0).at ("id");
    const auto next = f.run ("clip.importAudio", {{"trackId", track}, {"filePath", loop}, {"start", 6.4}});
    const auto result = f.dispatcher.dispatch ("clip.setWarp", {{"clipId", id}, {"enabled", true}});
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::clipOverlap);
    CHECK (result.error().data.at ("clipId") == next.at ("clip").at ("id"));
    CHECK (result.error().data.at ("detectedBpm") == 150.0);
    CHECK (result.error().data.at ("newLength").get<double>() == Approx (8.0));
    CHECK (result.error().message.find (" is 150.0 BPM, which makes the clip 8.0 beats long") != std::string::npos);

    const auto given = f.dispatcher.dispatch ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 150}});
    REQUIRE_FALSE (given.ok());
    CHECK_FALSE (given.error().data.contains ("detectedBpm"));
}

TEST_CASE ("T-133 analysis.detectTempo reads a file or the file of a clip", "[tempo][commands]")
{
    Fixture f;
    const auto loop = f.write ("loop.wav", drumLoop (rock(), 120.0, 2));
    const auto ofFile = f.run ("analysis.detectTempo", {{"filePath", loop}}); // no project is open
    CHECK (ofFile.at ("bpm") == 120.0);
    CHECK (ofFile.at ("beats").size() == 8);
    CHECK_FALSE (f.run ("analysis.detectTempo", {{"filePath", loop}, {"includeBeats", false}}).contains ("beats"));
    f.fails ({{"clipId", "1"}}, ErrorCode::noProject);

    const auto id = f.clipOf (loop, 90.0);
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", 3}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 1}});
    CHECK (f.run ("analysis.detectTempo", {{"clipId", id}}) == ofFile);

    CHECK (f.fails (json::object(), ErrorCode::invalidParams).at ("path") == "params.filePath");
    CHECK (f.fails ({{"clipId", id}, {"filePath", loop}}, ErrorCode::invalidParams).at ("path") == "params.clipId");
    CHECK (f.fails ({{"filePath", "loop.wav"}}, ErrorCode::invalidParams).at ("path") == "params.filePath");
    CHECK (f.fails ({{"filePath", loop + "x"}}, ErrorCode::notFound).at ("path") == loop + "x");
    f.fails ({{"clipId", "nope"}}, ErrorCode::clipNotFound);
    const auto text = f.testEngine.tempDir().file ("text.wav");
    REQUIRE (text.replaceWithText ("no audio"));
    CHECK (f.fails ({{"filePath", text.getFullPathName().toStdString()}}, ErrorCode::invalidParams).at ("path") ==
           "params.filePath");
    // Nothing can be a beat in silence.
    juce::AudioBuffer<float> silence (1, 48000);
    silence.clear();
    CHECK (f.run ("analysis.detectTempo", {{"filePath", f.write ("silence.wav", silence)}}) ==
           json{{"confidence", 0.0}, {"beats", json::array()}});
}

TEST_CASE ("T-133 a tempo is detected once per content, a failure is tried again", "[tempo]")
{
    Fixture f;
    std::atomic<int> calls{0};
    std::atomic<bool> failing{true};
    auto& detections = f.dispatcher.context().tempoDetections();
    detections.setDetectFunctionForTests (
        [&] (const juce::File& file, const std::atomic<bool>&) -> vibe::model::TempoDetections::Outcome
        {
            ++calls;
            if (failing)
                throw std::runtime_error ("no luck");
            TempoDetection result;
            result.bpm = static_cast<double> (file.getSize());
            return result;
        });
    const auto path = f.write ("a.wav", vibe::test::sineBuffer (0.1, 440.0, 48000.0, 1));
    f.fails ({{"filePath", path}}, ErrorCode::ioError);
    failing = false;
    const auto first = f.run ("analysis.detectTempo", {{"filePath", path}});
    CHECK (f.run ("analysis.detectTempo", {{"filePath", path}}) == first);
    CHECK (calls == 2);
    f.write ("a.wav", vibe::test::sineBuffer (0.2, 440.0, 48000.0, 1));
    CHECK (f.run ("analysis.detectTempo", {{"filePath", path}}) != first);
    CHECK (calls == 3);
}

TEST_CASE ("T-133 what a request holds is not forgotten, however many files, not even a failure", "[tempo]")
{
    Fixture f;
    auto& detections = f.dispatcher.context().tempoDetections();
    std::atomic<int> calls{0};
    detections.setDetectFunctionForTests (
        [&] (const juce::File& file, const std::atomic<bool>&) -> vibe::model::TempoDetections::Outcome
        {
            ++calls;
            if (file.getFileName() == "0")
                return vibe::model::AudioFileFailure{vibe::model::AudioFileError::ioError, "no luck", ""};
            return TempoDetection{};
        });
    std::vector<juce::File> files; // none of them exists, which is enough here
    for (int i = 0; i < 150; ++i)
        files.push_back (f.testEngine.tempDir().file (std::to_string (i).c_str()));
    {
        const auto hold = detections.hold (files);
        const auto deadline = juce::Time::getMillisecondCounter() + 20000;
        while (!hold.isFinished() && juce::Time::getMillisecondCounter() < deadline)
            juce::Thread::sleep (2);
        REQUIRE (hold.isFinished());
        const vibe::model::TempoDetections::ScopedNoWaiting noWaiting (detections);
        for (int round = 0; round < 2; ++round)
        {
            CHECK (detections.hold (files).isFinished()); // another request, or the next look at the same one
            for (const auto& file : files)
                CHECK (detections.get (file) != nullptr);
        }
        CHECK (calls == 150);
    }
    // Nobody needs them any more: the failure is tried again, and only some of the others are kept.
    CHECK (std::holds_alternative<vibe::model::AudioFileFailure> (*detections.get (files.front())));
    CHECK (calls == 151);
    (void)detections.get (files[1]);
    CHECK (calls == 152);
    (void)detections.get (files.back());
    CHECK (calls == 152);
}
