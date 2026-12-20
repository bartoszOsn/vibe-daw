#pragma once

#include "vibe/analysis/LevelStats.h"
#include "vibe/analysis/SpectrumStats.h"

#include <cstddef>
#include <string>

namespace vibe::analysis
{
/**
    Plain-English description of an analysis (T-064): 2-5 short sentences for an AI agent that mixes music, built by
    fixed rules from the level statistics (T-060) and the band energies (T-061). Pure and deterministic: the same
    numbers always give the same text, numbers are formatted without the C/C++ locale, and sentences and clauses
    always come in the same order:

    1. Loudness and dynamics: integrated loudness with its class, crest factor with its class, loudness range.
    2. Peaks: clipping (clippedSamples > 0) with the level reduction that brings the true peak to -1 dBTP, else
       inter-sample peaks / little headroom, else the peak levels.
    3. Spectrum: the band with the most energy, bass vs mid, energy above 2 kHz, the strongest bump and dip, energy
       outside 20 Hz-20 kHz.
    4. Stereo: width class from the correlation, left/right balance.

    A silent signal gets two sentences instead (it is silent, what to check). Should the text exceed maxLength (only
    with extreme, unrealistic numbers), optional clauses are left out in a fixed order: energy outside the bands, dip,
    bump, share above 2 kHz, loudness range, balance, level advice. Every threshold below is also listed in
    the schema description of the `description` result field of analysis.analyze; describeAnalysisRules() renders
    them as text and a unit test checks that the schema contains exactly that text.
*/
namespace describe
{
/** Silent when the overall sample peak is below this level (dBFS). */
inline constexpr double silentPeakDb = -90.0;

/** Loudness classes by integrated loudness (LUFS), each "above" the given value: very loud, loud, about the
    -14 LUFS streaming level, moderate, quiet; anything lower is very quiet. */
inline constexpr double veryLoudLufs = -9.0;
inline constexpr double loudLufs = -13.0;
inline constexpr double streamingLufs = -15.0;
inline constexpr double moderateLufs = -23.0;
inline constexpr double quietLufs = -35.0;

/** Crest factor classes (dB): below denseCrestDb dense/heavily compressed, above dynamicCrestDb punchy/dynamic. */
inline constexpr double denseCrestDb = 8.0;
inline constexpr double dynamicCrestDb = 15.0;

/** True peak ceiling (dBTP): above it the peak sentence warns and says how far to lower the level. */
inline constexpr double truePeakCeilingDb = -1.0;

/** Bass vs mid band energy (dB): bass-heavy when bass is at least bassHeavyDb above mid, thin low end when it is at
    least thinLowEndDb below mid. */
inline constexpr double bassHeavyDb = 6.0;
inline constexpr double thinLowEndDb = 3.0;

/** Share of the 20 Hz-20 kHz energy in upperMid + presence + air (above 2 kHz): bright from brightShare, dull below
    dullShare. */
inline constexpr double brightShare = 0.25;
inline constexpr double dullShare = 0.02;

/** Bump / dip of an inner band (bass .. presence): its energy per octave (relativeDb - 10 log10(octaves)) is at
    least bumpDb above / dipDb below the mean of its two neighbours' values. Only the strongest of each is named. */
inline constexpr double bumpDb = 6.0;
inline constexpr double dipDb = 10.0;

/** Energy outside 20 Hz-20 kHz (DC offset, rumble, ultrasonics) is reported from this share of the total. */
inline constexpr double outsideShare = 0.10;

/** Stereo width classes by correlation: practically mono from monoCorrelation, moderate from moderateCorrelation,
    wide from wideCorrelation, very wide from 0, out of phase below 0. */
inline constexpr double monoCorrelation = 0.95;
inline constexpr double moderateCorrelation = 0.6;
inline constexpr double wideCorrelation = 0.2;

/** Left/right RMS difference (dB) from which the balance is reported. */
inline constexpr double balanceDb = 3.0;

/** Upper bound of the description length (characters, ASCII). */
inline constexpr std::size_t maxLength = 600;
} // namespace describe

/** The description of `levels` and `spectrum` (see above). ASCII only, at most describe::maxLength characters. */
[[nodiscard]] std::string describeAnalysis (const LevelStats& levels, const SpectrumStats& spectrum);

/** The rules and thresholds of describeAnalysis() as one English paragraph, rendered from the constants above (used
    in the schema description; a unit test keeps both in sync). */
[[nodiscard]] std::string describeAnalysisRules();

/** Locale-independent fixed-point formatting: `value` rounded to `decimals` (0..3) digits after a '.', with a '-'
    only when the rounded value is negative and a '+' when `plusSign` and it is positive. Non-finite values read 0;
    values are clamped to +-1e9. */
[[nodiscard]] std::string formatFixed (double value, int decimals, bool plusSign = false);
} // namespace vibe::analysis
