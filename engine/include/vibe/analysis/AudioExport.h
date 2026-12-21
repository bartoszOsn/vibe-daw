#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <cstdint>
#include <optional>
#include <string>

namespace vibe
{
/** Sample peak that normalize aims for, in dBFS (T-083). */
inline constexpr double exportNormalizeTargetDb = -0.1;

/** How far past the last clip end a song export renders to catch the effect tail, in seconds (T-083). */
inline constexpr double exportMaxTailSeconds = 10.0;

/** Level below which an export's effect tail counts as ended, in dBFS after normalize (T-083). */
inline constexpr double exportTailThresholdDb = -90.0;

/** peakDb reported for digital silence (and the floor for anything quieter). */
inline constexpr double exportSilenceDb = -200.0;

/** How a rendered 32-bit float WAV becomes the exported WAV (T-083). */
struct WavEncodeOptions
{
    /** 16 or 24 (integer PCM) or 32 (IEEE float). */
    int bitDepth = 24;

    /** Scale the whole file so its highest sample peak is exportNormalizeTargetDb (silence stays unchanged). */
    bool normalize = false;

    /** TPDF dither (two uniform random values, +-1 LSB peak) before rounding to 16/24 bits; ignored for 32-bit. */
    bool dither = false;

    /** Seed of the dither noise; the same seed and input give the same file. */
    std::int64_t ditherSeed = 0x5eed;

    /** When set, the source is longer than the wanted range: frames after this many are an effect tail and are
        kept only up to the last frame with a sample at or above exportTailThresholdDb (after normalize). When unset,
        the whole source is written. */
    std::optional<std::int64_t> tailStartSample;
};

/** Outcome of encodeWav(). No exceptions: check ok / error. */
struct WavEncodeResult
{
    bool ok = false;
    std::string error;
    std::int64_t numSamples = 0;  ///< Frames written.
    std::int64_t tailSamples = 0; ///< Frames written after tailStartSample (0 without a tail).
    int numChannels = 0;
    double sampleRate = 0.0;
    double gainDb = 0.0;             ///< Gain applied by normalize.
    double peakDb = exportSilenceDb; ///< Peak of what was written, after gain, before quantization and dither.
    bool dithered = false;
    /** Samples of the written frames that were NaN or infinite in the source (counted per channel) and were written
        as 0. They are ignored for normalize and the tail too. Non-zero means a plugin misbehaved. */
    std::int64_t nonFiniteSamples = 0;
};

/**
    Reads `source` (any WAV JUCE reads; normally the 32-bit float master render) and writes `destination` as a WAV
    with the requested bit depth, applying the effect-tail trim, normalize and dither of `options`. Integer samples
    are round(x * 2^(bits-1)) (+ dither) clamped to the integer range, so an undithered export differs from the
    float source by at most half an LSB. Non-finite source samples (NaN, +-inf) are replaced with 0 and counted. Streams
   in blocks; never holds the whole file in memory. Any thread.
*/
[[nodiscard]] WavEncodeResult encodeWav (const juce::File& source, const juce::File& destination,
                                         const WavEncodeOptions& options);
} // namespace vibe
