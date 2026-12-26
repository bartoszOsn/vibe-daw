#include "vibe/analysis/Masking.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <locale>
#include <sstream>

namespace vibe::analysis
{
namespace
{
constexpr auto numBins = static_cast<std::size_t> (LiveSpectrum::numBins);
constexpr int halfBand = LiveSpectrum::binsPerBand / 2;
/** Both have to sound for this many frames of a segment, so a single click is no finding. */
constexpr double leastFrames = 2.0;

double octavesPerBin() noexcept
{
    return std::log2 (LiveSpectrum::highestHz / LiveSpectrum::lowestHz) / static_cast<double> (numBins - 1);
}

double frequencyAt (double bin) noexcept
{
    return LiveSpectrum::lowestHz * std::exp2 (bin * octavesPerBin());
}

/** What the tilt adds at every bin: 0 dB at 1 kHz. */
const std::array<double, numBins>& tilt()
{
    static const auto values = []
    {
        std::array<double, numBins> result{};
        for (std::size_t i = 0; i < numBins; ++i)
            result[i] = masking::tiltDbPerOctave * std::log2 (frequencyAt (static_cast<double> (i)) / 1000.0);
        return result;
    }();
    return values;
}

struct Sums
{
    std::array<double, numBins> overlap{};
    std::array<double, numBins> difference{}; ///< level of A minus B, weighted with the overlap
    std::array<double, numBins> presence{};   ///< the smaller sum of both prominences
};

Sums sumOver (const MaskingTrack& a, const MaskingTrack& b, std::size_t firstFrame, std::size_t endFrame)
{
    std::array<float, numBins> overlap{};
    std::array<float, numBins> difference{};
    std::array<float, numBins> presenceA{};
    std::array<float, numBins> presenceB{};
    for (auto frame = firstFrame; frame < endFrame; ++frame)
    {
        const auto* const levelsA = a.levels.data() + frame * numBins;
        const auto* const levelsB = b.levels.data() + frame * numBins;
        const auto* const prominenceA = a.prominence.data() + frame * numBins;
        const auto* const prominenceB = b.prominence.data() + frame * numBins;
        const bool both = a.audible[frame] != 0 && b.audible[frame] != 0;
        // Raw arrays: a debug build does not inline the operators of std::array.
        auto* const overlapSum = overlap.data();
        auto* const differenceSum = difference.data();
        auto* const sumA = presenceA.data();
        auto* const sumB = presenceB.data();
        for (std::size_t i = 0; i < numBins; ++i)
        {
            sumA[i] += prominenceA[i];
            sumB[i] += prominenceB[i];
            if (!both || !(prominenceA[i] > 0.0f) || !(prominenceB[i] > 0.0f))
                continue;
            const auto value = maskingOverlap (levelsA[i], prominenceA[i], levelsB[i], prominenceB[i]);
            overlapSum[i] += value;
            differenceSum[i] += value * (levelsA[i] - levelsB[i]);
        }
    }

    Sums sums;
    for (std::size_t i = 0; i < numBins; ++i)
    {
        sums.overlap[i] = static_cast<double> (overlap[i]);
        sums.difference[i] = static_cast<double> (difference[i]);
        sums.presence[i] = static_cast<double> (std::min (presenceA[i], presenceB[i]));
    }
    return sums;
}

std::vector<float> overlapShare (const Sums& sums)
{
    std::vector<float> share (numBins, 0.0f);
    for (std::size_t i = 0; i < numBins; ++i)
        if (sums.presence[i] >= leastFrames)
            share[i] = static_cast<float> (sums.overlap[i] / sums.presence[i]);
    return share;
}

/** The power of a track in some bins and in all of them. */
struct Share
{
    double inside = 0.0;
    double all = 0.0;

    void add (const MaskingTrack& track, const MaskingSegment& segment, const MaskedArea& area)
    {
        for (auto frame = segment.firstFrame; frame < segment.endFrame; ++frame)
        {
            const auto* const row = track.power.data() + frame * numBins;
            for (int i = 0; i < static_cast<int> (numBins); ++i)
            {
                all += static_cast<double> (row[i]);
                if (i >= area.first && i <= area.last)
                    inside += static_cast<double> (row[i]);
            }
        }
    }
    [[nodiscard]] double value() const noexcept { return all > 0.0 ? inside / all : 0.0; }
};

/** Areas of several segments that are one finding. */
struct Collected
{
    double firstSum = 0.0;
    double lastSum = 0.0;
    double count = 0.0;
    double overlap = 0.0;
    double presence = 0.0;
    double difference = 0.0;
    double frames = 0.0;
    Share shareOfA;
    Share shareOfB;
    std::vector<std::size_t> segments;

    [[nodiscard]] double first() const noexcept { return firstSum / count; }
    [[nodiscard]] double last() const noexcept { return lastSum / count; }

    /** The common part of both, as a share of the narrower one. */
    [[nodiscard]] double match (const MaskedArea& area) const noexcept
    {
        const auto common = std::min (last(), static_cast<double> (area.last)) -
                            std::max (first(), static_cast<double> (area.first)) + 1.0;
        return common / (std::min (last() - first(), static_cast<double> (area.last - area.first)) + 1.0);
    }
};

/** Without the locale: "90", "2.5 k". */
std::string frequencyText (double hz)
{
    std::ostringstream text;
    text.imbue (std::locale::classic());
    if (hz >= 1000.0)
        text << std::round (hz / 100.0) / 10.0 << " k";
    else
        text << (hz < 100.0 ? std::round (hz) : 5.0 * std::round (hz / 5.0)) << " ";
    return text.str();
}

std::string decibelText (double db)
{
    return std::to_string (std::lround (db)) + " dB";
}
} // namespace

std::vector<float> maskingLevels (std::span<const double> spectrum)
{
    std::vector<float> levels (numBins, static_cast<float> (LiveSpectrum::floorDb));
    if (spectrum.size() != numBins)
        return levels;
    const auto last = static_cast<int> (numBins) - 1;
    std::array<double, numBins> powers{};
    for (std::size_t i = 0; i < numBins; ++i)
        powers[i] = std::pow (10.0, spectrum[i] / 10.0);
    const auto* const values = powers.data();
    for (int i = 0; i <= last; ++i)
    {
        double sum = 0.0;
        for (int k = std::max (0, i - halfBand); k <= std::min (last, i + halfBand); ++k)
            sum += values[k];
        levels[static_cast<std::size_t> (i)] = static_cast<float> (
            std::max (LiveSpectrum::floorDb, 10.0 * std::log10 (sum / (LiveSpectrum::binsPerBand + 1))));
    }
    return levels;
}

double MaskingReference::update (std::span<const float> levels, double seconds) noexcept
{
    reference = std::max (LiveSpectrum::floorDb, reference - masking::referenceFallDbPerSecond * seconds);
    const auto& raise = tilt();
    for (std::size_t i = 0; i < std::min (levels.size(), numBins); ++i)
        reference = std::max (reference, static_cast<double> (levels[i]) + raise[i]);
    return reference;
}

std::vector<float> maskingProminence (std::span<const float> levels, double reference)
{
    std::vector<float> prominence (numBins, 0.0f);
    if (levels.size() != numBins || reference < masking::quietestReferenceDb)
        return prominence;
    const auto& raise = tilt();
    for (std::size_t i = 0; i < numBins; ++i)
    {
        const auto below = static_cast<double> (levels[i]) + raise[i] - reference;
        prominence[i] = static_cast<float> (std::clamp (
            (below - masking::noProminenceDb) / (masking::fullProminenceDb - masking::noProminenceDb), 0.0, 1.0));
    }
    return prominence;
}

double MaskedArea::lowHz() const noexcept
{
    return frequencyAt (std::min (first + halfBand, (first + last) / 2 - 1));
}

double MaskedArea::highHz() const noexcept
{
    return frequencyAt (std::max (last - halfBand, (first + last) / 2 + 1));
}

std::vector<MaskedArea> maskedAreas (std::span<const float> overlap)
{
    std::vector<MaskedArea> areas;
    for (int i = 0; i < static_cast<int> (overlap.size()); ++i)
    {
        if (static_cast<double> (overlap[static_cast<std::size_t> (i)]) < masking::edgeOverlap)
            continue;
        if (!areas.empty() && i - areas.back().last <= masking::largestGapBins + 1)
            areas.back().last = i;
        else
            areas.push_back ({i, i});
    }
    std::erase_if (
        areas,
        [&overlap] (const MaskedArea& area)
        {
            const auto core =
                std::count_if (overlap.begin() + area.first, overlap.begin() + area.last + 1,
                               [] (float value) { return static_cast<double> (value) >= masking::areaOverlap; });
            return area.last - area.first + 1 < masking::smallestAreaBins || core < masking::smallestCoreBins;
        });
    return areas;
}

void MaskingTrack::addProminence (double secondsPerFrame)
{
    MaskingReference reference;
    prominence.clear();
    prominence.reserve (levels.size());
    power.resize (levels.size());
    const auto& raise = tilt();
    for (std::size_t i = 0; i < levels.size(); ++i)
        power[i] = static_cast<float> (std::pow (10.0, (static_cast<double> (levels[i]) + raise[i % numBins]) / 10.0));
    audible.assign (frames(), 0);
    for (std::size_t frame = 0; frame < frames(); ++frame)
    {
        const std::span<const float> row (levels.data() + frame * numBins, numBins);
        const auto values = maskingProminence (row, reference.update (row, secondsPerFrame));
        audible[frame] = std::any_of (values.begin(), values.end(), [] (float value) { return value > 0.0f; }) ? 1 : 0;
        prominence.insert (prominence.end(), values.begin(), values.end());
    }
}

bool MaskingTrack::isSilent() const noexcept
{
    return std::none_of (audible.begin(), audible.end(), [] (char frame) { return frame != 0; });
}

std::vector<MaskingArea> findMasking (const MaskingTrack& a, const MaskingTrack& b,
                                      std::span<const MaskingSegment> segments, double secondsPerFrame)
{
    std::vector<Collected> found;
    for (std::size_t s = 0; s < segments.size(); ++s)
    {
        const auto sums = sumOver (a, b, segments[s].firstFrame, segments[s].endFrame);
        const auto share = overlapShare (sums);
        for (const auto& area : maskedAreas (share))
        {
            // The same band in another bar is the same finding.
            auto best = std::max_element (found.begin(), found.end(), [&area] (const auto& x, const auto& y)
                                          { return x.match (area) < y.match (area); });
            if (best == found.end() || best->match (area) < 0.5)
                best = found.insert (found.end(), Collected{});
            best->firstSum += area.first;
            best->lastSum += area.last;
            best->count += 1.0;
            best->shareOfA.add (a, segments[s], area);
            best->shareOfB.add (b, segments[s], area);
            for (auto i = static_cast<std::size_t> (area.first); i <= static_cast<std::size_t> (area.last); ++i)
                if (static_cast<double> (share[i]) >= masking::areaOverlap)
                {
                    best->overlap += sums.overlap[i];
                    best->presence += sums.presence[i];
                    best->difference += sums.difference[i];
                }
            if (best->segments.empty() || best->segments.back() != s)
            {
                best->segments.push_back (s);
                best->frames += static_cast<double> (segments[s].endFrame - segments[s].firstFrame);
            }
        }
    }

    std::vector<MaskingArea> result;
    for (auto& entry : found)
    {
        const MaskedArea bins{static_cast<int> (std::lround (entry.first())),
                              static_cast<int> (std::lround (entry.last()))};
        MaskingArea area;
        area.lowHz = bins.lowHz();
        area.highHz = bins.highHz();
        area.strength = entry.overlap / entry.presence;
        area.differenceDb = entry.difference / entry.overlap;
        area.hiddenShare = (area.differenceDb < 0.0 ? entry.shareOfA : entry.shareOfB).value();
        if (area.hiddenShare < masking::leastHiddenShare)
            continue;
        area.segments = std::move (entry.segments);
        area.importance = area.strength * area.hiddenShare * std::sqrt (entry.frames * secondsPerFrame);
        result.push_back (std::move (area));
    }
    return result;
}

MaskingProfile maskingProfile (const MaskingTrack& a, const MaskingTrack& b)
{
    const auto share = overlapShare (sumOver (a, b, 0, a.frames()));
    const auto meanLevels = [] (const MaskingTrack& track)
    {
        std::vector<double> means (numBins, 0.0);
        for (std::size_t i = 0; i < track.levels.size(); ++i)
            means[i % numBins] += std::pow (10.0, static_cast<double> (track.levels[i]) / 10.0);
        for (auto& mean : means)
            mean =
                std::max (LiveSpectrum::floorDb,
                          10.0 * std::log10 (mean / static_cast<double> (std::max<std::size_t> (1, track.frames()))));
        return means;
    };
    return {{share.begin(), share.end()}, meanLevels (a), meanLevels (b)};
}

std::string describeMasking (const MaskingText& finding)
{
    // Where the overlap falls below masking::areaOverlap, and 1.5 dB more.
    constexpr auto clearDb =
        masking::noOverlapDb - masking::areaOverlap * (masking::noOverlapDb - masking::fullOverlapDb) + 1.5;
    const auto hidden = "\"" + finding.hiddenName + "\"";
    const auto other = "\"" + finding.maskingName + "\"";
    const auto low = frequencyText (finding.lowHz);
    const auto high = frequencyText (finding.highHz);
    // "60-100 Hz", but "800 Hz-1.2 kHz"
    const auto band = (low.back() == high.back() ? low.substr (0, low.find (' ')) : low + "Hz") + "-" + high + "Hz";

    auto text = hidden + " and " + other + " compete at " + band + " in " + finding.where + ": ";
    text += finding.differenceDb < 1.0
                ? "they are equally loud there and hide each other. "
                : hidden + " is " + decibelText (finding.differenceDb) + " quieter there and partly hidden. ";
    text += "About " + std::to_string (std::lround (finding.hiddenShare * 10.0) * 10) + " % of the sound of " + hidden +
            " is in this band. ";
    text += "Choose which one leads there and cut the other in this band: " + hidden + " by about " +
            decibelText (std::max (2.0, clearDb - finding.differenceDb)) + " or " + other + " by about " +
            decibelText (clearDb + finding.differenceDb) + ".";
    return text;
}
} // namespace vibe::analysis
