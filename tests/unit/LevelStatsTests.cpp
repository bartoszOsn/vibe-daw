// T-060: loudness and level statistics (vibe::analysis::measureLevels).
// AC1-AC4 plus reference cases synthesised from EBU Tech 3341 (loudness) and EBU Tech 3342 (loudness range).

#include "vibe/analysis/LevelStats.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <random>
#include <utility>
#include <vector>

using Catch::Approx;
using vibe::analysis::levelFloorDb;
using vibe::analysis::LevelStats;
using vibe::analysis::measureLevels;

namespace
{
/** A piece of a test signal: `seconds` of the tone at `dbfs` peak level per channel. */
struct Segment
{
    double seconds;
    double dbfs;
};

/** A phase-continuous sine (identical in every channel) whose peak level changes per segment, as in EBU Tech 3341. */
juce::AudioBuffer<float> toneSequence (const std::vector<Segment>& segments, double sampleRate = 48000.0,
                                       double frequency = 1000.0, int channels = 2)
{
    std::int64_t total = 0;
    for (const auto& s : segments)
        total += std::llround (s.seconds * sampleRate);
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (total));
    std::int64_t n = 0;
    for (const auto& s : segments)
    {
        const auto amplitude = std::pow (10.0, s.dbfs / 20.0);
        const auto end = n + std::llround (s.seconds * sampleRate);
        for (; n < end; ++n)
        {
            const auto value = static_cast<float> (
                amplitude * std::sin (2.0 * std::numbers::pi * frequency * static_cast<double> (n) / sampleRate));
            for (int ch = 0; ch < channels; ++ch)
                buffer.setSample (ch, static_cast<int> (n), value);
        }
    }
    return buffer;
}

bool allFinite (const LevelStats& stats)
{
    bool ok = std::isfinite (stats.integratedLufs) && std::isfinite (stats.maxShortTermLufs) &&
              std::isfinite (stats.maxMomentaryLufs) && std::isfinite (stats.loudnessRangeLu) &&
              std::isfinite (stats.samplePeakDb) && std::isfinite (stats.truePeakDb) &&
              std::isfinite (stats.crestFactorDb) && std::isfinite (stats.correlation);
    for (const auto& ch : stats.channels)
        ok = ok && std::isfinite (ch.samplePeakDb) && std::isfinite (ch.truePeakDb) && std::isfinite (ch.rmsDb);
    return ok;
}
} // namespace

TEST_CASE ("T-060 AC1 EBU Tech 3341 test 1: 20 s 1 kHz stereo sine at -23 dBFS measures -23.0 LUFS integrated")
{
    const auto stats = measureLevels (toneSequence ({{20.0, -23.0}}), 48000.0);
    CHECK (stats.integratedLufs == Approx (-23.0).margin (0.1));
    // A steady tone has the same momentary and short-term loudness, and no loudness range.
    CHECK (stats.maxMomentaryLufs == Approx (-23.0).margin (0.1));
    CHECK (stats.maxShortTermLufs == Approx (-23.0).margin (0.1));
    CHECK (stats.loudnessRangeLu == Approx (0.0).margin (0.1));
}

TEST_CASE ("T-060 AC1 EBU Tech 3341 test 1 at 44.1 kHz (K-weighting derived for the sample rate)")
{
    CHECK (measureLevels (toneSequence ({{20.0, -23.0}}, 44100.0), 44100.0).integratedLufs ==
           Approx (-23.0).margin (0.1));
}

TEST_CASE ("T-060 EBU Tech 3341 test 2: 20 s 1 kHz stereo sine at -33 dBFS measures -33.0 LUFS")
{
    CHECK (measureLevels (toneSequence ({{20.0, -33.0}}), 48000.0).integratedLufs == Approx (-33.0).margin (0.1));
}

TEST_CASE ("T-060 EBU Tech 3341 test 3: relative gate removes -36 dBFS sections around -23 dBFS")
{
    const auto stats = measureLevels (toneSequence ({{10.0, -36.0}, {60.0, -23.0}, {10.0, -36.0}}), 48000.0);
    CHECK (stats.integratedLufs == Approx (-23.0).margin (0.1));
}

TEST_CASE ("T-060 EBU Tech 3341 test 4: absolute and relative gates (-72/-36/-23/-36/-72 dBFS)")
{
    const auto stats = measureLevels (
        toneSequence ({{10.0, -72.0}, {10.0, -36.0}, {60.0, -23.0}, {10.0, -36.0}, {10.0, -72.0}}), 48000.0);
    CHECK (stats.integratedLufs == Approx (-23.0).margin (0.1));
}

TEST_CASE ("T-060 EBU Tech 3341 test 5: -26/-20/-26 dBFS (20 s, 20.1 s, 20 s) measures -23.0 LUFS")
{
    const auto stats = measureLevels (toneSequence ({{20.0, -26.0}, {20.1, -20.0}, {20.0, -26.0}}), 48000.0);
    CHECK (stats.integratedLufs == Approx (-23.0).margin (0.1));
}

TEST_CASE ("T-060 max momentary and short-term loudness follow a louder burst")
{
    // 1 s at -13 dBFS inside -23 dBFS: a 400 ms momentary block fits the burst; the 3 s short-term window holds
    // 1 s at -13 and 2 s at -23 (mean square 10^-1.3 / 3 + 2 * 10^-2.3 / 3).
    const auto stats = measureLevels (toneSequence ({{10.0, -23.0}, {1.0, -13.0}, {10.0, -23.0}}), 48000.0);
    CHECK (stats.maxMomentaryLufs == Approx (-13.0).margin (0.1));
    const auto expectedShortTerm = 10.0 * std::log10 ((std::pow (10.0, -1.3) + 2.0 * std::pow (10.0, -2.3)) / 3.0);
    CHECK (stats.maxShortTermLufs == Approx (expectedShortTerm).margin (0.1));
}

TEST_CASE ("T-060 EBU Tech 3342 test 1: -20 then -30 dBFS has a loudness range of 10 LU")
{
    CHECK (measureLevels (toneSequence ({{20.0, -20.0}, {20.0, -30.0}}), 48000.0).loudnessRangeLu ==
           Approx (10.0).margin (1.0));
}

TEST_CASE ("T-060 EBU Tech 3342 test 2: -20 then -15 dBFS has a loudness range of 5 LU")
{
    CHECK (measureLevels (toneSequence ({{20.0, -20.0}, {20.0, -15.0}}), 48000.0).loudnessRangeLu ==
           Approx (5.0).margin (1.0));
}

TEST_CASE ("T-060 EBU Tech 3342 test 3: -40 then -20 dBFS has a loudness range of 20 LU")
{
    CHECK (measureLevels (toneSequence ({{20.0, -40.0}, {20.0, -20.0}}), 48000.0).loudnessRangeLu ==
           Approx (20.0).margin (1.0));
}

TEST_CASE ("T-060 EBU Tech 3342 test 4: -50/-35/-20/-35/-50 dBFS has a loudness range of 15 LU")
{
    const auto stats = measureLevels (
        toneSequence ({{20.0, -50.0}, {20.0, -35.0}, {20.0, -20.0}, {20.0, -35.0}, {20.0, -50.0}}), 48000.0);
    CHECK (stats.loudnessRangeLu == Approx (15.0).margin (1.0));
}

TEST_CASE ("T-060 AC2 sine at fs/4 with 45 degree phase: sample peak -3.01 dBFS, true peak 0.0 dBTP")
{
    for (const auto sampleRate : {48000.0, 44100.0})
    {
        CAPTURE (sampleRate);
        CHECK (vibe::analysis::truePeakOversampling (sampleRate) >= 4);
        const int length = static_cast<int> (sampleRate); // 1 s
        juce::AudioBuffer<float> buffer (2, length);
        for (int n = 0; n < length; ++n)
        {
            const auto value = static_cast<float> (
                std::sin (std::numbers::pi / 2.0 * static_cast<double> (n) + std::numbers::pi / 4.0));
            buffer.setSample (0, n, value);
            buffer.setSample (1, n, value);
        }
        const auto stats = measureLevels (buffer, sampleRate);
        CHECK (stats.samplePeakDb == Approx (-3.01).margin (0.05));
        CHECK (stats.truePeakDb == Approx (0.0).margin (0.5));
        REQUIRE (stats.channels.size() == 2);
        CHECK (stats.channels[1].samplePeakDb == Approx (-3.01).margin (0.05));
        CHECK (stats.channels[1].truePeakDb == Approx (0.0).margin (0.5));
        CHECK (stats.clippedSamples == 0);
    }
}

TEST_CASE ("T-060 true peak of a low-frequency sine equals its sample peak, and is never below it")
{
    const auto stats = measureLevels (toneSequence ({{2.0, -6.0}}, 48000.0, 997.0), 48000.0);
    CHECK (stats.samplePeakDb == Approx (-6.0).margin (0.01));
    CHECK (stats.truePeakDb == Approx (-6.0).margin (0.05));

    std::mt19937 random (60);
    std::uniform_real_distribution<float> noise (-0.5f, 0.5f);
    juce::AudioBuffer<float> buffer (1, 48000);
    for (int n = 0; n < buffer.getNumSamples(); ++n)
        buffer.setSample (0, n, noise (random));
    const auto noiseStats = measureLevels (buffer, 48000.0);
    CHECK (noiseStats.truePeakDb >= noiseStats.samplePeakDb);
}

TEST_CASE ("T-060 AC3 RMS of a full-scale sine is -3.01 dBFS; silence returns the floor value without NaN")
{
    const auto sine = measureLevels (toneSequence ({{1.0, 0.0}}, 48000.0, 997.0), 48000.0);
    REQUIRE (sine.channels.size() == 2);
    CHECK (sine.channels[0].rmsDb == Approx (-3.01).margin (0.01));
    CHECK (sine.channels[1].rmsDb == Approx (-3.01).margin (0.01));
    CHECK (sine.crestFactorDb == Approx (3.01).margin (0.02));

    juce::AudioBuffer<float> silence (2, 48000 * 5);
    silence.clear();
    const auto stats = measureLevels (silence, 48000.0);
    CHECK (allFinite (stats));
    REQUIRE (stats.channels.size() == 2);
    for (const auto& ch : stats.channels)
    {
        CHECK (ch.rmsDb == Approx (levelFloorDb));
        CHECK (ch.samplePeakDb == Approx (levelFloorDb));
        CHECK (ch.truePeakDb == Approx (levelFloorDb));
    }
    CHECK (levelFloorDb == Approx (-160.0));
    CHECK (stats.integratedLufs == Approx (levelFloorDb));
    CHECK (stats.maxMomentaryLufs == Approx (levelFloorDb));
    CHECK (stats.maxShortTermLufs == Approx (levelFloorDb));
    CHECK (stats.samplePeakDb == Approx (levelFloorDb));
    CHECK (stats.truePeakDb == Approx (levelFloorDb));
    CHECK (stats.loudnessRangeLu == Approx (0.0));
    CHECK (stats.crestFactorDb == Approx (0.0));
    CHECK (stats.clippedSamples == 0);
    CHECK (stats.correlation == Approx (0.0));
}

TEST_CASE ("T-060 AC3 degenerate input (no samples, no channels, short or non-finite) never yields NaN")
{
    juce::AudioBuffer<float> empty (2, 0);
    const auto none = measureLevels (empty, 48000.0);
    CHECK (allFinite (none));
    CHECK (none.integratedLufs == Approx (levelFloorDb));

    const auto noChannels = measureLevels (std::span<const float* const>{}, 100, 48000.0);
    CHECK (allFinite (noChannels));
    CHECK (noChannels.channels.empty());

    // 100 ms: shorter than any loudness window, but levels are still measured.
    auto shortTone = toneSequence ({{0.1, -6.0}});
    const auto shortStats = measureLevels (shortTone, 48000.0);
    CHECK (allFinite (shortStats));
    CHECK (shortStats.integratedLufs == Approx (levelFloorDb));
    CHECK (shortStats.samplePeakDb == Approx (-6.0).margin (0.01));

    shortTone.setSample (0, 10, std::numeric_limits<float>::quiet_NaN());
    shortTone.setSample (1, 20, std::numeric_limits<float>::infinity());
    const auto nonFinite = measureLevels (shortTone, 48000.0);
    CHECK (allFinite (nonFinite));
    CHECK (nonFinite.clippedSamples == 2);
    CHECK (nonFinite.samplePeakDb == Approx (-6.0).margin (0.01));

    CHECK (allFinite (measureLevels (shortTone, 0.0)));
}

TEST_CASE ("T-060 clipped samples are counted at and above full scale over all channels")
{
    juce::AudioBuffer<float> buffer (2, 1000);
    buffer.clear();
    buffer.setSample (0, 1, 1.0f);
    buffer.setSample (0, 2, -1.5f);
    buffer.setSample (1, 3, 2.0f);
    buffer.setSample (1, 4, 0.999f);
    const auto stats = measureLevels (buffer, 48000.0);
    CHECK (stats.clippedSamples == 3);
    CHECK (stats.samplePeakDb == Approx (20.0 * std::log10 (2.0)).margin (0.001));
    CHECK (stats.channels[0].samplePeakDb == Approx (20.0 * std::log10 (1.5)).margin (0.001));
}

TEST_CASE ("T-060 AC4 correlation is +1 for identical and -1 for inverted channels")
{
    auto buffer = toneSequence ({{1.0, -6.0}});
    CHECK (measureLevels (buffer, 48000.0).correlation == Approx (1.0).margin (0.01));

    for (int n = 0; n < buffer.getNumSamples(); ++n)
        buffer.setSample (1, n, -buffer.getSample (0, n));
    CHECK (measureLevels (buffer, 48000.0).correlation == Approx (-1.0).margin (0.01));

    // Independent noise is uncorrelated; a mono buffer counts as identical channels.
    std::mt19937 random (4);
    std::uniform_real_distribution<float> noise (-0.5f, 0.5f);
    for (int n = 0; n < buffer.getNumSamples(); ++n)
    {
        buffer.setSample (0, n, noise (random));
        buffer.setSample (1, n, noise (random));
    }
    CHECK (measureLevels (buffer, 48000.0).correlation == Approx (0.0).margin (0.05));
    CHECK (measureLevels (toneSequence ({{1.0, -6.0}}, 48000.0, 1000.0, 1), 48000.0).correlation == Approx (1.0));
}
