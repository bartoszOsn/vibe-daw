#pragma once

#include "vibe/analysis/OnsetEnvelope.h"

#include <cmath>
#include <cstddef>
#include <vector>

namespace vibe::analysis
{
/** Tempo and beats of a recording (T-133, docs/decisions/T-133.md). */
struct TempoDetection
{
    /** Average tempo, 0 if nothing in the recording can be a beat. May be half or double of what a musician would say:
        a rhythm does not always tell. */
    double bpm = 0.0;
    /** 0..1: how clearly the recording has a beat. From reliableConfidence on, bpm can be used without asking. */
    double confidence = 0.0;
    /** Times of the beats in seconds from the start of the recording, increasing. */
    std::vector<double> beats;
    /** Slowest and fastest tempo along the recording, each over beatsPerLocalTempo beats (both bpm for a shorter one).
     */
    double slowestBpm = 0.0;
    double fastestBpm = 0.0;

    /** How far the tempo drifts: fastest minus slowest, in percent of bpm. */
    [[nodiscard]] double driftPercent() const noexcept
    {
        return bpm > 0.0 ? (fastestBpm - slowestBpm) / bpm * 100.0 : 0.0;
    }

    /** True if a steady `otherBpm` describes the recording as well as bpm: from the first to the last beat it moves
        none by more than `seconds`. */
    [[nodiscard]] bool fits (double otherBpm, double seconds = 0.02) const noexcept
    {
        return beats.size() > 1 && std::abs (otherBpm / bpm - 1.0) * (beats.back() - beats.front()) <= seconds;
    }
};

inline constexpr double reliableConfidence = 0.5;
inline constexpr std::size_t beatsPerLocalTempo = 16;

/** Range of the detected tempo. */
inline constexpr double minDetectedBpm = 50.0;
inline constexpr double maxDetectedBpm = 210.0;

/**
    Finds the beat of a recording from its onsets. The tempo may drift: it is followed along the recording.

    1. The autocorrelation of the onsets, in windows of 8 s every second, says how well each tempo fits there.
    2. The best path through the windows gives the tempo over time (dynamic programming, small steps only).
    3. The best series of beats is the one on strong onsets with distances close to that tempo (dynamic programming).
    4. Each beat moves to the exact place of its onset, if it has one.

    Any thread but the audio thread. Deterministic.
*/
[[nodiscard]] TempoDetection detectTempo (const OnsetEnvelope& onsets);
} // namespace vibe::analysis
