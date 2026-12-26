#pragma once

#include "vibe/analysis/LiveSpectrum.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace vibe::analysis
{
/**
    Which tracks hide each other, where and when (T-150, docs/decisions/T-150.md). Pure functions, no state of the
   engine.

    One definition for the agent (analysis.masking) and the EQ panel (T-166): everything starts from the spectra of
    LiveSpectrum, which live.data has too. ui/src/panels/masking.ts has the same per-moment functions (maskingLevels to
    maskedAreas); tests/fixtures/masking-table.json, written from these here, is what both are tested against. Change
    them together.

    For one moment, per frequency:
    1. Level: the mean power within a third of an octave around it (about one critical band).
    2. Prominence of each track, 0..1: is this an important part of its sound? Its level, raised by tiltDbPerOctave
       towards high frequencies as music falls off there, against its own recent maximum (MaskingReference).
    3. Overlap 0..1: 1 if both are prominent and within fullOverlapDb of each other, falling to 0 at noOverlapDb. Beyond
       that one of them clearly leads there, which is what a mix wants. So this finds tracks that compete, not every
       quiet sound under a loud one.

    Over time (findMasking) the overlap is compared with the time in which the less present of the two sounds there. So
   a kick that hits four times in a bar counts in full, and a bass that is silent or ducked during the hits does not.

    An area is only a finding if a good part of the quieter track's sound is in it (leastHiddenShare): in every mix some
    harmonic of one part meets a note of another. The panel marks such areas, too.
*/
namespace masking
{
inline constexpr double fullOverlapDb = 3.0;
inline constexpr double noOverlapDb = 12.0;
inline constexpr double fullProminenceDb = -6.0; ///< against the track's reference
inline constexpr double noProminenceDb = -18.0;
inline constexpr double tiltDbPerOctave = 3.0;
inline constexpr double referenceFallDbPerSecond = 3.0;
/** A track below this level (after the tilt, dBFS) is never prominent. */
inline constexpr double quietestReferenceDb = -60.0;
/** Overlap from here on is an area where the tracks hide each other. */
inline constexpr double areaOverlap = 0.5;
/** The area goes on as far as the overlap is at least this: near the edges of a sound its level varies. */
inline constexpr double edgeOverlap = 0.35;
/** Gaps of up to this many bins inside an area are ignored. */
inline constexpr int largestGapBins = 3;
/** An area is at least a third of an octave wide, as one critical band makes a single tone, and reaches areaOverlap in
    at least half of that. */
inline constexpr int smallestAreaBins = LiveSpectrum::binsPerBand;
inline constexpr int smallestCoreBins = smallestAreaBins / 2;
/** findMasking() reports an area only if this share of the sound of the quieter track (power after the tilt) is in it.
 */
inline constexpr double leastHiddenShare = 0.2;
} // namespace masking

/** Step 1: the level per critical band around every frequency of a LiveSpectrum (numBins values in dB). */
[[nodiscard]] std::vector<float> maskingLevels (std::span<const double> spectrum);

/** The highest recent level of a track, after the tilt. Follows a louder sound at once and falls slowly. */
class MaskingReference final
{
public:
    /** `levels`: maskingLevels(); `seconds`: time since the last call. Returns the new reference in dB. */
    double update (std::span<const float> levels, double seconds) noexcept;

private:
    double reference = LiveSpectrum::floorDb;
};

/** Step 2: the prominence (0..1) at every frequency of a track with this reference. */
[[nodiscard]] std::vector<float> maskingProminence (std::span<const float> levels, double reference);

/** Step 3: the overlap (0..1) of two tracks at one frequency. */
[[nodiscard]] inline float maskingOverlap (float levelA, float prominenceA, float levelB, float prominenceB) noexcept
{
    constexpr auto none = static_cast<float> (masking::noOverlapDb);
    constexpr auto width = static_cast<float> (masking::noOverlapDb - masking::fullOverlapDb);
    const auto difference = levelA > levelB ? levelA - levelB : levelB - levelA;
    if (difference >= none)
        return 0.0f;
    const auto closeness = (none - difference) / width;
    const auto prominence = prominenceA < prominenceB ? prominenceA : prominenceB;
    return closeness < 1.0f ? closeness * prominence : prominence;
}

/** Bins [first, last] of LiveSpectrum. */
struct MaskedArea
{
    int first = 0;
    int last = 0;

    /** The band that both tracks fill, in Hz: without the half critical band that step 1 adds on both sides. */
    [[nodiscard]] double lowHz() const noexcept;
    [[nodiscard]] double highHz() const noexcept;
};

/** The areas in which `overlap` (numBins values) reaches masking::areaOverlap. */
[[nodiscard]] std::vector<MaskedArea> maskedAreas (std::span<const float> overlap);

/** One track over time, as findMasking() takes it: a row of LiveSpectrum::numBins values per frame. */
struct MaskingTrack
{
    std::vector<float> levels;     ///< maskingLevels() of every frame
    std::vector<float> prominence; ///< filled by addProminence()
    std::vector<float> power;      ///< linear, after the tilt; filled by addProminence()
    std::vector<char> audible;     ///< per frame: prominent somewhere

    [[nodiscard]] std::size_t frames() const noexcept
    {
        return levels.size() / static_cast<std::size_t> (LiveSpectrum::numBins);
    }
    /** Fills the others from levels. */
    void addProminence (double secondsPerFrame);
    /** Never prominent. */
    [[nodiscard]] bool isSilent() const noexcept;
};

/** Frames [firstFrame, endFrame) that are judged together: a bar. */
struct MaskingSegment
{
    std::size_t firstFrame = 0;
    std::size_t endFrame = 0;
};

/** Two tracks hide each other in a band, in some segments. */
struct MaskingArea
{
    double lowHz = 0.0;
    double highHz = 0.0;
    double strength = 0.0;     ///< masking::areaOverlap..1: mean overlap while both play, where it reaches areaOverlap
    double differenceDb = 0.0; ///< mean level of A minus that of B there
    double hiddenShare = 0.0;  ///< masking::leastHiddenShare..1: how much of the quieter track is in the band
    std::vector<std::size_t> segments; ///< ascending
    double importance = 0.0;           ///< for sorting: strength, hidden share and duration
};

/** Where `a` and `b` hide each other. Both need addProminence() and the same number of frames. */
[[nodiscard]] std::vector<MaskingArea> findMasking (const MaskingTrack& a, const MaskingTrack& b,
                                                    std::span<const MaskingSegment> segments, double secondsPerFrame);

/** Per frequency over all frames: the overlap, compared as in findMasking(), and the mean level of each track. */
struct MaskingProfile
{
    std::vector<double> overlap;
    std::vector<double> levelsA;
    std::vector<double> levelsB;
};
[[nodiscard]] MaskingProfile maskingProfile (const MaskingTrack& a, const MaskingTrack& b);

/** What describeMasking() needs to know. */
struct MaskingText
{
    std::string hiddenName;
    std::string maskingName;
    double lowHz = 0.0;
    double highHz = 0.0;
    double strength = 0.0;
    double differenceDb = 0.0; ///< the hidden track is this much quieter, >= 0
    double hiddenShare = 0.0;
    std::string where; ///< e.g. "bars 3-4"
};

/** One finding in plain English, with the cut that ends it. */
[[nodiscard]] std::string describeMasking (const MaskingText& finding);
} // namespace vibe::analysis
