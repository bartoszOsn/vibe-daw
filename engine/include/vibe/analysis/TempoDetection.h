#pragma once

#include "vibe/analysis/OnsetEnvelope.h"
#include "vibe/analysis/Transients.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <vector>

namespace vibe::analysis
{
/** Another tempo that a recording may have. */
struct TempoAlternative
{
    double bpm = 0.0;
    /** How well it fits the recording, on the scale of TempoDetection::confidence, and at most that. Not how likely it
       is: half and double of the beat fit most music about as well as the beat. */
    double confidence = 0.0;
};

/** Tempo and beats of a recording (T-133, docs/decisions/T-133.md). */
struct TempoDetection
{
    /** Average tempo, 0 if nothing in the recording can be a beat. Taken from all beats, so a misplaced one hardly
        changes it. May be half or double of what a musician would say: a rhythm does not always tell. */
    double bpm = 0.0;
    /** 0..1: how clearly the recording has an even beat. From reliableConfidence on, bpm or its half or its double is
        the tempo; the confidence does not say which of them (see alternatives). Short recordings are only reliable if
        they are a whole number of beats long, as loops are. */
    double confidence = 0.0;
    /** Half and double of bpm, as far as they are in the detected range, and another tempo if it fits almost as well as
        bpm. The best first. */
    std::vector<TempoAlternative> alternatives;
    /** Times of the beats in seconds from the start of the recording, increasing. */
    std::vector<double> beats;
    /** Slowest and fastest tempo along the recording, each over beatsPerLocalTempo beats (both bpm for a shorter one).
     */
    double slowestBpm = 0.0;
    double fastestBpm = 0.0;
    /** T-134: the hits. detectTempo() leaves them empty; model::detectFileTempo() finds them in the same pass. */
    std::vector<Transient> transients = {};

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

    1. The autocorrelation of the onsets, in windows of 8 s every 2 s, says how well each tempo fits there.
    2. The best path through the windows gives the tempo over time (dynamic programming, small steps only).
    3. The best series of beats is the one on strong onsets with distances close to that tempo (dynamic programming).
    4. Each beat moves to the exact place of its onset, if it has one.
    5. The tempo is that of the even distances between the beats. Uneven ones lower the confidence.

    Any thread but the audio thread. Deterministic. Once `cancel` is true it soon returns, with any result.
*/
[[nodiscard]] TempoDetection detectTempo (const OnsetEnvelope& onsets, const std::atomic<bool>* cancel = nullptr);
} // namespace vibe::analysis
