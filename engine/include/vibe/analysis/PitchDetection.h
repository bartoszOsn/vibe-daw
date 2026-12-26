#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace vibe::analysis
{
/** The pitch of a recording of one note, such as a bass or synth sample (T-149, docs/decisions/T-149.md). */
struct PitchEstimate
{
    double frequencyHz = 0.0;
    int midiNote = 0;        ///< the nearest note of A4 = 440 Hz; 60 = C4 as elsewhere in Vibe
    double cents = 0.0;      ///< from that note, -50..50
    double confidence = 0.0; ///< share of the sound that has this pitch, 0..1
};

struct Key
{
    int tonic = 0; ///< 0 = C, 1 = C#, ... 11 = B
    bool minor = false;

    [[nodiscard]] bool operator== (const Key&) const = default;
};

/** The key of music with several notes. */
struct KeyEstimate
{
    Key key;
    Key alternative;          ///< the next best one, mostly a relative or a fifth apart
    double confidence = 0.0;  ///< 0..1: how well the notes fit the key, and better than others
    double tuningCents = 0.0; ///< how far the notes are from A4 = 440 Hz, -50..50
};

struct PitchAnalysis
{
    std::optional<PitchEstimate> pitch; ///< absent for chords, music, noise and most drums
    std::optional<KeyEstimate> key;     ///< absent if there are fewer than four different notes, or none
};

/** "F#3" for 54; sharps only, as in the piano roll. */
[[nodiscard]] std::string noteName (int midiNote);
/** "F# minor". */
[[nodiscard]] std::string keyName (const Key& key);

/**
    Finds the pitch or the key of a recording. `channels`: one or two, `sampleRate` 40 kHz or more.

    Pitch: the period of up to 200 frames (YIN), each refined over as many periods as fit in the frame; reported if at
    least half of the sound has the same pitch, within 35 cents. 30 Hz to 2 kHz.
    Key: the strength of the 12 pitch classes from the peaks of the spectrum, compared with the profiles of the 24 keys
    (Krumhansl and Kessler). The tuning is the mean distance of the peaks from equal temperament.

    Any thread but the audio thread. Deterministic. Once `cancel` is true it soon returns, with any result.
*/
[[nodiscard]] PitchAnalysis analysePitch (std::span<const float* const> channels, std::int64_t numSamples,
                                          double sampleRate, const std::atomic<bool>* cancel = nullptr);
} // namespace vibe::analysis
