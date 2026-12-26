#pragma once

#include "vibe/BackgroundTask.h"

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

/** Outcome of encodeWav() and encodeMp3(). No exceptions: check ok / error. */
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
    /** MP3 only: samples of encoder delay at the start and padding at the end of the stream, as recorded in the
        LAME tag (a gapless decoder drops them; numSamples excludes them). */
    int encoderDelay = 0;
    int encoderPadding = 0;
};

/** The constant MP3 bit rates export offers, in kbit/s (T-084). */
inline constexpr int exportMp3Bitrates[] = {128, 192, 320};

/** How a rendered 32-bit float WAV becomes an MP3 (T-084). */
struct Mp3EncodeOptions
{
    /** Constant bit rate in kbit/s: one of exportMp3Bitrates. */
    int bitrateKbps = 320;

    /** As in WavEncodeOptions. */
    bool normalize = false;
    std::optional<std::int64_t> tailStartSample;

    /** ID3v2.3 TIT2 / TPE1 text (UTF-8); empty = no frame. Without both, no ID3 tag is written. */
    std::string title;
    std::string artist;
};

/** An ID3v2.3 tag with TIT2 (title) and TPE1 (artist) text frames, UTF-16 with BOM (ID3v2.3 has no UTF-8; this is
    the encoding Windows, macOS and players read). Empty strings are skipped; empty result when both are empty. */
[[nodiscard]] juce::MemoryBlock makeId3v2Tag (const std::string& titleUtf8, const std::string& artistUtf8);

/**
    Reads `source` like encodeWav (same tail trim and normalize; non-finite samples become 0 and are counted) and
    writes `destination` as a constant bit rate MPEG-1 Layer III file encoded with libmp3lame: the ID3v2.3 tag (if
    any), then the audio frames, the first of which is the LAME/Info tag frame (written into a buffer with
    lame_get_lametag_frame and patched in at the end; no FILE* crosses the DLL boundary, docs/THIRD_PARTY.md).
    The sample rate must be one MPEG-1 supports (32000, 44100 or 48000 Hz); it is kept (LAME never resamples).
    Streams in blocks. Any thread except the audio thread. With `control`: throws TaskCancelled between two blocks when
    the task is given up, and leaves a partial file.
*/
[[nodiscard]] WavEncodeResult encodeMp3 (const juce::File& source, const juce::File& destination,
                                         const Mp3EncodeOptions& options, const TaskControl* control = nullptr);

/**
    Reads `source` (any WAV JUCE reads; normally the 32-bit float master render) and writes `destination` as a WAV
    with the requested bit depth, applying the effect-tail trim, normalize and dither of `options`. Integer samples
    are round(x * 2^(bits-1)) (+ dither) clamped to the integer range, so an undithered export differs from the
    float source by at most half an LSB. Non-finite source samples (NaN, +-inf) are replaced with 0 and counted. Streams
   in blocks; never holds the whole file in memory. Any thread. `control`: as encodeMp3().
*/
[[nodiscard]] WavEncodeResult encodeWav (const juce::File& source, const juce::File& destination,
                                         const WavEncodeOptions& options, const TaskControl* control = nullptr);
} // namespace vibe
