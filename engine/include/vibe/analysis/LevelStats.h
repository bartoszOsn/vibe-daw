#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstdint>
#include <span>
#include <vector>

namespace vibe::analysis
{
/**
    Loudness and level statistics of an audio buffer (T-060, part of the analysis "ears").

    A pure, offline DSP function: it reads the samples, allocates its own scratch memory and keeps no state, so it
    may run on any thread except the audio thread.

    Conventions:
    - Levels below `levelFloorDb` (and silence) are reported as `levelFloorDb` (-160 dB), the same value that stands
      for -inf in JSON for the level meters (ADR-059). No result is ever NaN or infinite.
    - Non-finite input samples (NaN, +-inf) count as clipped and are treated as 0 for every other statistic.
    - Loudness weights every channel with 1.0 (mono and stereo per ITU-R BS.1770-4; surround weights are not applied).
*/

/** The value that stands for -inf dB / dBFS / LUFS (ADR-059). */
inline constexpr double levelFloorDb = -160.0;

/** A sample counts as clipped when its absolute value is at or above this level (0 dBFS), or it is not finite. */
inline constexpr float clipLevel = 1.0f;

/** Levels of one channel. */
struct ChannelLevels
{
    double samplePeakDb = levelFloorDb; ///< Highest absolute sample value, dBFS.
    double truePeakDb = levelFloorDb;   ///< Highest absolute value of the oversampled signal, dBTP.
    double rmsDb = levelFloorDb;        ///< Root mean square over the whole buffer, dBFS (full-scale sine: -3.01).
};

/** Statistics of a whole buffer. */
struct LevelStats
{
    /** Integrated loudness, ITU-R BS.1770-4: K-weighting, 400 ms blocks with 75 % overlap, absolute gate -70 LUFS,
        relative gate -10 LU. levelFloorDb when no block passes the gates (silence, or shorter than 400 ms). */
    double integratedLufs = levelFloorDb;

    /** Highest short-term loudness (3 s window, 100 ms steps, ungated). levelFloorDb when shorter than 3 s. */
    double maxShortTermLufs = levelFloorDb;

    /** Highest momentary loudness (400 ms window, 100 ms steps, ungated). levelFloorDb when shorter than 400 ms. */
    double maxMomentaryLufs = levelFloorDb;

    /** Loudness range, EBU Tech 3342: short-term values (3 s, 100 ms steps) gated at -70 LUFS absolute and -20 LU
        relative; the difference between their 95th and 10th percentiles, in LU. 0 when no value passes the gates. */
    double loudnessRangeLu = 0.0;

    /** Highest sample peak over all channels, dBFS. */
    double samplePeakDb = levelFloorDb;

    /** Highest true peak over all channels, dBTP (see truePeakOversampling()); never below samplePeakDb. */
    double truePeakDb = levelFloorDb;

    /** Sample peak (all channels) minus RMS (all channels together), dB. 0 for silence. Full-scale sine: 3.01. */
    double crestFactorDb = 0.0;

    /** Number of clipped samples (see clipLevel), summed over all channels. */
    std::int64_t clippedSamples = 0;

    /** Stereo correlation of channels 0 and 1 over the whole buffer, sum(L*R) / sqrt(sum(L*L) * sum(R*R)), in
        [-1, 1]: +1 identical, -1 inverted, 0 uncorrelated. 1 for a mono buffer; 0 when either channel is silent. */
    double correlation = 0.0;

    /** Per-channel levels, in channel order. */
    std::vector<ChannelLevels> channels;
};

/** Oversampling factor of the true-peak measurement at `sampleRate`: at least 4, and enough to reach 176.4 kHz at
    lower sample rates (at most 16). */
[[nodiscard]] int truePeakOversampling (double sampleRate) noexcept;

/** Measures `numSamples` samples of each channel (each pointer must have numSamples samples). Returns floor values
    (and no channels) when there are no channels, no samples or sampleRate <= 0. */
[[nodiscard]] LevelStats measureLevels (std::span<const float* const> channels, std::int64_t numSamples,
                                        double sampleRate);

/** measureLevels() over every channel of `buffer`. */
[[nodiscard]] LevelStats measureLevels (const juce::AudioBuffer<float>& buffer, double sampleRate);

/** measureLevels() of the span [begin, begin + count) of every channel of `buffer`, with the rest of the buffer as
    context for the true peak (T-063, ADR-061): the oversampling filter reads the real samples around the span instead
    of assuming silence, and only the inter-sample positions inside the span (from its first sample to its end) are
    measured, so a span cut out of continuous material shows no overshoot that the material does not contain. Every
    other statistic covers the span only and equals measureLevels() of the span. Returns floor values (and no
    channels) when the span is empty or does not lie inside the buffer. */
[[nodiscard]] LevelStats measureLevels (const juce::AudioBuffer<float>& buffer, double sampleRate, std::int64_t begin,
                                        std::int64_t count);
} // namespace vibe::analysis
