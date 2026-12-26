// T-149: pitch of single notes, and key and tuning of music (analysis.analyzeFile); docs/decisions/T-149.md.

#include "vibe/analysis/PitchDetection.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <cmath>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using Catch::Approx;
using vibe::analysis::analysePitch;
using vibe::analysis::PitchAnalysis;

namespace
{
constexpr double rate = 48000.0;
constexpr double twoPi = 2.0 * std::numbers::pi;

double frequencyOf (double note)
{
    return 440.0 * std::exp2 ((note - 69.0) / 12.0);
}

/** Adds a note with `overtones` (1/n each) that decays slowly. */
void addNote (std::vector<float>& out, double start, double seconds, double note, int overtones, double gain = 0.15)
{
    const auto first = static_cast<std::size_t> (start * rate);
    const auto count = static_cast<std::size_t> (seconds * rate);
    for (int overtone = 1; overtone <= overtones; ++overtone)
        for (std::size_t i = 0; i < count && first + i < out.size(); ++i)
        {
            const auto t = static_cast<double> (i) / rate;
            const auto edge = std::min ({1.0, t / 0.01, (seconds - t) / 0.01});
            out[first + i] += static_cast<float> (gain / overtone * edge * std::exp (-0.8 * t) *
                                                  std::sin (twoPi * frequencyOf (note) * overtone * t + overtone));
        }
}

PitchAnalysis analyse (const std::vector<float>& audio)
{
    const float* const channels[] = {audio.data(), audio.data()};
    return analysePitch (channels, static_cast<std::int64_t> (audio.size()), rate);
}

/** Chords (triads over a bass, semitones from the tonic) and a melody of the scale, one chord a second. */
std::vector<float> song (int tonic, bool minor, double tuning)
{
    const std::vector<std::vector<int>> chords =
        minor ? std::vector<std::vector<int>>{{0, 3, 7},  {5, 8, 12}, {-2, 2, 5},  {0, 3, 7},
                                              {-4, 0, 3}, {5, 8, 12}, {7, 11, 14}, {0, 3, 7}}
              : std::vector<std::vector<int>>{{0, 4, 7},  {5, 9, 12}, {7, 11, 14}, {0, 4, 7},
                                              {-3, 0, 4}, {5, 9, 12}, {7, 11, 14}, {0, 4, 7}};
    std::vector<float> out (static_cast<std::size_t> (8.0 * rate));
    for (std::size_t i = 0; i < chords.size(); ++i)
    {
        const auto start = static_cast<double> (i);
        const auto base = 60 + tonic + tuning;
        addNote (out, start, 1.0, base + chords[i][0] - 24, 8, 0.2);
        for (const auto step : chords[i])
            addNote (out, start, 1.0, base + step, 5, 0.1);
        addNote (out, start, 0.5, base + 12 + chords[i][2], 3, 0.08);
        addNote (out, start + 0.5, 0.5, base + 12 + chords[i][1], 3, 0.08);
    }
    return out;
}
} // namespace

TEST_CASE ("T-149 the pitch of a single note is found, with its cents", "[analysis][pitch]")
{
    const auto note = GENERATE (28.0, 36.2, 45.0, 54.0, 60.37, 69.0, 81.7, 93.0);
    const auto overtones = GENERATE (1, 6);
    std::vector<float> audio (static_cast<std::size_t> (1.5 * rate));
    addNote (audio, 0.1, 1.2, note, overtones);
    const auto result = analyse (audio);
    CAPTURE (note, overtones);
    REQUIRE (result.pitch);
    CHECK (result.pitch->midiNote + result.pitch->cents / 100.0 == Approx (note).margin (0.03));
    CHECK (result.pitch->frequencyHz == Approx (frequencyOf (note)).epsilon (0.002));
    CHECK (result.pitch->confidence > 0.8);
    CHECK_FALSE (result.key);
}

TEST_CASE ("T-149 chords and noise have no pitch, noise and drums no key", "[analysis][pitch]")
{
    std::vector<float> chord (static_cast<std::size_t> (2.0 * rate));
    for (const auto note : {60, 64, 67})
        addNote (chord, 0.0, 2.0, note, 4);
    CHECK_FALSE (analyse (chord).pitch);

    std::mt19937 random (149);
    std::uniform_real_distribution<float> value (-0.3f, 0.3f);
    std::vector<float> noise (static_cast<std::size_t> (4.0 * rate));
    for (auto& sample : noise)
        sample = value (random);
    CHECK_FALSE (analyse (noise).pitch);
    CHECK_FALSE (analyse (noise).key);

    std::vector<float> drums (static_cast<std::size_t> (4.0 * rate));
    for (int hit = 0; hit < 8; ++hit)
    {
        double phase = 0.0;
        for (std::size_t i = 0; i < static_cast<std::size_t> (0.4 * rate); ++i)
        {
            const auto t = static_cast<double> (i) / rate;
            phase += twoPi * (50.0 + 110.0 * std::exp (-30.0 * t)) / rate;
            const auto snare = static_cast<double> (value (random)) * std::exp (-24.0 * t);
            const auto kick = 0.8 * std::sin (phase) * std::exp (-14.0 * t);
            drums[static_cast<std::size_t> (hit * 0.5 * rate) + i] = static_cast<float> (hit % 2 == 0 ? kick : snare);
        }
    }
    CHECK_FALSE (analyse (drums).key);

    CHECK_FALSE (analyse (std::vector<float> (static_cast<std::size_t> (2.0 * rate))).pitch); // silence
    CHECK_FALSE (analyse (std::vector<float> (static_cast<std::size_t> (2.0 * rate))).key);
    CHECK_FALSE (analyse (std::vector<float> (100, 0.5f)).pitch); // too short
}

TEST_CASE ("T-149 the key and tuning of music are found", "[analysis][pitch]")
{
    const auto tonic = GENERATE (0, 2, 5, 6, 9, 11);
    const auto minor = GENERATE (false, true);
    const auto tuning = GENERATE (0.0, 0.25, -0.4);
    const auto result = analyse (song (tonic, minor, tuning));
    CAPTURE (tonic, minor, tuning);
    CHECK_FALSE (result.pitch);
    REQUIRE (result.key);
    CAPTURE (keyName (result.key->key), keyName (result.key->alternative), result.key->confidence);
    CHECK (result.key->key == vibe::analysis::Key{tonic, minor});
    CHECK (result.key->tuningCents == Approx (tuning * 100.0).margin (4.0));
    CHECK (result.key->confidence > 0.2);
}

TEST_CASE ("T-149 names of notes and keys", "[analysis][pitch]")
{
    CHECK (vibe::analysis::noteName (60) == "C4");
    CHECK (vibe::analysis::noteName (54) == "F#3");
    CHECK (vibe::analysis::noteName (0) == "C-1");
    CHECK (vibe::analysis::noteName (-1) == "B-2");
    CHECK (vibe::analysis::keyName ({6, true}) == "F# minor");
    const std::atomic<bool> cancel{true};
    const std::vector<float> audio (static_cast<std::size_t> (rate), 0.5f);
    const float* const channels[] = {audio.data()};
    CHECK_FALSE (analysePitch (channels, static_cast<std::int64_t> (audio.size()), rate, &cancel).key);
}
