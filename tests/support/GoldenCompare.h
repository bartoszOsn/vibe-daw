#pragma once

// Golden render comparison (T-013).
//
// Compares a rendered audio file with a stored "golden" reference file, sample by sample, with a
// per-sample absolute tolerance and a threshold on the RMS of the difference signal. Goldens live
// in tests/goldens/ (see tests/goldens/README.md). A missing golden is never created implicitly:
// (re)recording requires the environment variable VIBE_UPDATE_GOLDENS=1.

#include <juce_audio_formats/juce_audio_formats.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <string>

namespace vibe::test
{
/** How close a render must be to its golden. Both limits must hold. */
struct GoldenTolerance
{
    /** Largest allowed |rendered - golden| for any single sample (linear, full scale = 1.0).
        Default ~ -80 dBFS: tight enough to catch any audible change, loose enough for float noise. */
    float maxAbsSampleDiff = 1.0e-4f;

    /** Largest allowed RMS of the difference signal over all channels, in dBFS.
        Default -85 dBFS: one 16-bit LSB is 3.05e-5 (-90.3 dBFS), so -90 would leave only ~0.3 dB of
        headroom and a widespread 1-2 LSB rounding drift between compilers (MSVC/clang/gcc, FMA)
        would fail while the per-sample limit (~3 LSB) allows it. -85 dBFS tolerates ~1.8 LSB RMS
        and is still far below anything audible. */
    double maxRmsDiffDb = -85.0;
};

/** Detailed result of comparing two audio files. */
struct AudioCompareResult
{
    bool equal = false;  ///< True when formats match and both tolerances hold.
    std::string summary; ///< Human-readable explanation (always set).

    bool formatMismatch = false;       ///< Sample rate, channel count or length differ (or a file is unreadable).
    float maxAbsDiff = 0.0f;           ///< Largest per-sample absolute difference.
    int maxAbsDiffChannel = 0;         ///< Channel of maxAbsDiff.
    std::int64_t maxAbsDiffSample = 0; ///< Sample index of maxAbsDiff.
    double rmsDiffDb = -std::numeric_limits<double>::infinity(); ///< RMS of the difference, dBFS.

    /** A sample in either file is NaN or infinite. Always a mismatch (NaN would otherwise slip
        through every comparison). The first such sample is reported below. */
    bool nonFinite = false;
    bool nonFiniteInRendered = false; ///< True: first non-finite sample is in the render, else the golden.
    int nonFiniteChannel = 0;         ///< Channel of the first non-finite sample.
    std::int64_t nonFiniteSample = 0; ///< Sample index of the first non-finite sample.
};

/** Compares two audio files (any format JUCE can read; WAV for goldens). */
[[nodiscard]] AudioCompareResult compareAudioFiles (const juce::File& rendered, const juce::File& golden,
                                                    const GoldenTolerance& tolerance = {});

/** Outcome of compareWithGolden(). */
struct GoldenResult
{
    bool passed = false;  ///< The test should pass.
    bool updated = false; ///< The golden file was (re)written (only with VIBE_UPDATE_GOLDENS=1).
    std::string message;  ///< Human-readable explanation (always set).
    juce::File goldenFile;
    std::optional<AudioCompareResult> comparison; ///< Set when a comparison was made.
};

/** The committed goldens folder (tests/goldens in the source tree). */
[[nodiscard]] juce::File defaultGoldenDirectory();

/** True when the environment variable VIBE_UPDATE_GOLDENS is exactly "1". */
[[nodiscard]] bool updateGoldensRequested();

/**
    Compares `rendered` with `<goldenDirectory>/<goldenName>`.

    `goldenName` must be a plain file name: names that are empty or ".", or contain a slash,
    backslash, ':' or "..", fail with a message (nothing is read or written).

    - Normal mode: a missing golden fails (with instructions); nothing is ever written.
    - VIBE_UPDATE_GOLDENS=1: a missing or differing golden is overwritten with a byte copy of
      `rendered` and the result passes with updated == true (callers should WARN with the message).
      A golden that already matches within tolerance is left untouched. A render that contains
      NaN or infinite samples is never recorded.
*/
[[nodiscard]] GoldenResult compareWithGolden (const juce::File& rendered, const juce::String& goldenName,
                                              const GoldenTolerance& tolerance = {},
                                              const juce::File& goldenDirectory = defaultGoldenDirectory());

/** Writes `buffer` as a WAV file (bitDepth 16, 24 or 32 = float). Returns false on failure. */
[[nodiscard]] bool writeWav (const juce::File& file, const juce::AudioBuffer<float>& buffer, double sampleRate,
                             int bitDepth);
} // namespace vibe::test
