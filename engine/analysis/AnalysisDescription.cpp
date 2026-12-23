#include "vibe/analysis/AnalysisDescription.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::analysis
{
namespace
{
using namespace describe;

constexpr std::size_t bassIndex = 1;
constexpr std::size_t midIndex = 3;
constexpr std::size_t firstHighIndex = 4; // upperMid, presence, air: above 2 kHz
static_assert (spectralBands[bassIndex].name == "bass" && spectralBands[midIndex].name == "mid" &&
                   spectralBands[firstHighIndex].lowHz == 2000.0 && spectralBands.size() == 7,
               "the description rules name these bands");

/** Shortest form of a threshold: up to 2 decimals, trailing zeros removed. */
std::string threshold (double value)
{
    auto text = formatFixed (value, 2);
    if (text.find ('.') != std::string::npos)
    {
        while (text.back() == '0')
            text.pop_back();
        if (text.back() == '.')
            text.pop_back();
    }
    return text;
}

/** `value` rounded to `decimals` exactly as formatFixed prints it (half away from zero). */
double roundedAs (double value, int decimals)
{
    double scale = 1.0;
    for (int i = 0; i < decimals; ++i)
        scale *= 10.0;
    return static_cast<double> (std::llround (std::clamp (value, -1e9, 1e9) * scale)) / scale;
}

/** formatFixed with at least `decimals` decimals, adding up to two more when needed so that the printed number
    falls into the same class as `value` (e.g. -8.99 LUFS is "very loud" and prints as -8.99, not -9.0). `classOf`
    maps a value to its class. Only a value within 0.0005 of a class threshold can still print on the other side. */
template <typename ClassOf>
std::string formatInClass (double value, int decimals, ClassOf&& classOf, bool plusSign = false)
{
    if (!std::isfinite (value))
        return formatFixed (value, decimals, plusSign);
    const auto wanted = classOf (value);
    auto places = decimals;
    while (places < std::min (decimals + 2, 3) && classOf (roundedAs (value, places)) != wanted)
        ++places;
    return formatFixed (value, places, plusSign);
}

/** A share 0..1 as a percentage: one decimal below 10 %, whole numbers above (more decimals when needed so the
    printed number falls into the same class as `share`, see formatInClass). */
template <typename ClassOf>
std::string percent (double share, ClassOf&& classOf)
{
    const auto value = 100.0 * share;
    return formatInClass (value, value < 9.95 ? 1 : 0,
                          [&classOf] (double printed) { return classOf (printed / 100.0); }) +
           "%";
}

std::string percent (double share)
{
    return percent (share, [] (double) { return 0; });
}

bool isFloor (double db)
{
    return db <= levelFloorDb;
}

/** One clause of a sentence. `dropOrder` > 0 marks an optional clause: if the whole description would exceed
    maxLength, optional clauses are left out, lowest dropOrder first (only extreme, unrealistic numbers get there). */
struct Clause
{
    std::string text;
    int dropOrder = 0;
};

/** A sentence: prefix + clauses joined by separator + ".". */
struct Sentence
{
    std::string prefix;
    std::vector<Clause> clauses;
    std::string separator;

    [[nodiscard]] std::string render (int dropUpTo) const
    {
        std::string text = prefix;
        bool first = true;
        for (const auto& clause : clauses)
        {
            if (clause.dropOrder > 0 && clause.dropOrder <= dropUpTo)
                continue;
            text += (first ? "" : separator) + clause.text;
            first = false;
        }
        return text + ".";
    }
};

/** Drop orders of the optional clauses (lowest goes first). */
constexpr int dropOutside = 1;
constexpr int dropDip = 2;
constexpr int dropBump = 3;
constexpr int dropHighShare = 4;
constexpr int dropLoudnessRange = 5;
constexpr int dropBalance = 6;
constexpr int dropAdvice = 7;
constexpr int lastDropOrder = dropAdvice;

/** Share of the band energy (0..1) from relativeDb. */
double shareOf (const BandEnergy& band)
{
    return isFloor (band.relativeDb) ? 0.0 : std::pow (10.0, band.relativeDb / 10.0);
}

/** Band energy per octave in dB (relativeDb - 10 log10(octaves)); floor stays floor. */
double perOctaveDb (std::size_t index, const std::array<BandEnergy, spectralBands.size()>& bands)
{
    const auto& band = bands[index];
    if (isFloor (band.relativeDb))
        return levelFloorDb;
    const auto octaves = std::log2 (spectralBands[index].highHz / spectralBands[index].lowHz);
    return band.relativeDb - 10.0 * std::log10 (octaves);
}

std::string_view bumpHint (std::size_t index)
{
    static constexpr std::array<std::string_view, 7> hints{"", "boomy", "muddy", "boxy", "harsh", "harsh", ""};
    return hints[index];
}

std::string_view dipHint (std::size_t index)
{
    static constexpr std::array<std::string_view, 7> hints{
        "", "weak low end", "thin", "hollow", "less clarity", "less clarity", ""};
    return hints[index];
}

std::string hzRange (std::size_t index)
{
    const auto hz = [] (double value)
    { return value >= 1000.0 ? threshold (value / 1000.0) + " kHz" : threshold (value) + " Hz"; };
    const auto& band = spectralBands[index];
    if ((band.lowHz >= 1000.0) == (band.highHz >= 1000.0))
    {
        auto low = hz (band.lowHz);
        low = low.substr (0, low.find (' '));
        return low + "-" + hz (band.highHz);
    }
    return hz (band.lowHz) + "-" + hz (band.highHz);
}

std::string_view loudnessClass (double lufs)
{
    if (lufs > veryLoudLufs)
        return "very loud";
    if (lufs > loudLufs)
        return "loud";
    if (lufs > streamingLufs)
        return "about the -14 LUFS streaming level";
    if (lufs > moderateLufs)
        return "moderate";
    if (lufs > quietLufs)
        return "quiet";
    return "very quiet";
}

std::string_view crestClass (double crestDb)
{
    if (crestDb < denseCrestDb)
        return "dense, heavily compressed";
    if (crestDb > dynamicCrestDb)
        return "punchy, very dynamic";
    return "moderate dynamics";
}

Sentence loudnessSentence (const LevelStats& levels)
{
    Sentence sentence{"", {}, ", "};
    std::string text;
    if (isFloor (levels.integratedLufs))
    {
        text = "No integrated loudness (under 400 ms or below the -70 LUFS gate)";
        double loudestRms = levelFloorDb;
        for (const auto& channel : levels.channels)
            loudestRms = std::max (loudestRms, channel.rmsDb);
        if (!isFloor (loudestRms))
            text += ", channel RMS up to " + formatFixed (loudestRms, 1) + " dBFS";
    }
    else
    {
        text = "Integrated loudness " + formatInClass (levels.integratedLufs, 1, loudnessClass) + " LUFS (" +
               std::string (loudnessClass (levels.integratedLufs)) + ")";
    }
    sentence.clauses.push_back ({text});
    sentence.clauses.push_back ({"crest factor " + formatInClass (levels.crestFactorDb, 1, crestClass) + " dB (" +
                                 std::string (crestClass (levels.crestFactorDb)) + ")"});
    if (!isFloor (levels.maxShortTermLufs)) // at least 3 s: the loudness range is measured
        sentence.clauses.push_back (
            {"loudness range " + formatFixed (levels.loudnessRangeLu, 1) + " LU", dropLoudnessRange});
    return sentence;
}

Sentence peakSentence (const LevelStats& levels)
{
    const auto truePeak = formatFixed (levels.truePeakDb, 1, true) + " dBTP";
    const auto reduction = levels.truePeakDb - truePeakCeilingDb;
    // At least 0.1 dB, so a true peak just above the ceiling never reads "lower the level by 0.0 dB".
    const auto lowerBy = "lower the level by " + formatFixed (std::max (reduction, 0.1), 1) + " dB for " +
                         threshold (truePeakCeilingDb) + " dBTP";
    if (levels.clippedSamples > 0 && levels.samplePeakDb < 0.0)
    {
        // Every finite sample is below 0 dBFS, so each counted sample is NaN or infinite (see LevelStats): a device or
        // plugin output error that lowering the level does not fix.
        return {"",
                {{"Not finite: " + std::to_string (levels.clippedSamples) +
                  " samples are NaN or infinite (a device or plugin output error, lowering the level does not fix it)"},
                 {"sample peak " + formatFixed (levels.samplePeakDb, 1, true) + " dBFS, true peak " + truePeak}},
                "; "};
    }
    if (levels.clippedSamples > 0)
    {
        Sentence sentence{"", {}, "; "};
        sentence.clauses.push_back ({"Clipping: " + std::to_string (levels.clippedSamples) +
                                     " samples at or above 0 dBFS, true peak " + truePeak});
        if (reduction > 0.0)
            sentence.clauses.push_back ({lowerBy, dropAdvice});
        return sentence;
    }
    if (levels.truePeakDb > 0.0)
        return {"",
                {{"No clipped samples, but inter-sample peaks reach " + truePeak + " (sample peak " +
                  formatFixed (levels.samplePeakDb, 1, true) + " dBFS)"},
                 {lowerBy, dropAdvice}},
                "; "};
    if (levels.truePeakDb > truePeakCeilingDb)
        return {"",
                {{"No clipped samples; true peak " + truePeak + " leaves under 1 dB of headroom (" + lowerBy + ")"}},
                ""};
    return {"",
            {{"Peaks: sample " + formatFixed (levels.samplePeakDb, 1, true) + " dBFS, true " + truePeak +
              ", no clipped samples"}},
            ""};
}

Sentence spectrumSentence (const SpectrumStats& spectrum)
{
    const auto& bands = spectrum.bands;
    if (!(spectrum.bandTotalPower > 0.0) ||
        std::all_of (bands.begin(), bands.end(), [] (const BandEnergy& band) { return isFloor (band.relativeDb); }))
        return {"Spectrum: ", {{"no energy between 20 Hz and 20 kHz"}}, ""};

    std::vector<Clause> clauses;

    // The band with the most energy (the lower band wins a tie).
    std::size_t loudest = 0;
    for (std::size_t i = 1; i < bands.size(); ++i)
        if (bands[i].relativeDb > bands[loudest].relativeDb)
            loudest = i;
    clauses.push_back ({"most energy in " + std::string (spectralBands[loudest].name) + " " + hzRange (loudest) + " (" +
                        percent (shareOf (bands[loudest])) + ")"});

    // Bass vs mid.
    const auto& bass = bands[bassIndex];
    const auto& mid = bands[midIndex];
    if (isFloor (mid.relativeDb) && !isFloor (bass.relativeDb))
        clauses.push_back ({"bass-heavy, no energy in mid"});
    else if (isFloor (bass.relativeDb) && !isFloor (mid.relativeDb))
        clauses.push_back ({"thin low end, no energy in bass"});
    else if (!isFloor (bass.relativeDb))
    {
        const auto difference = bass.relativeDb - mid.relativeDb;
        const auto balanceClass = [] (double value) {
            return value >= bassHeavyDb ? 1 : value <= -thinLowEndDb ? -1 : 0;
        };
        const auto amount = formatInClass (std::abs (difference), 1, [&] (double magnitude)
                                           { return balanceClass (difference < 0.0 ? -magnitude : magnitude); }) +
                            " dB";
        if (difference >= bassHeavyDb)
            clauses.push_back ({"bass-heavy, bass " + amount + " above mid"});
        else if (difference <= -thinLowEndDb)
            clauses.push_back ({"thin low end, bass " + amount + " below mid"});
        else
            clauses.push_back ({"bass " + amount + (difference < 0.0 ? " below" : " above") + " mid"});
    }

    // Energy above 2 kHz.
    double high = 0.0;
    for (std::size_t i = firstHighIndex; i < bands.size(); ++i)
        high += shareOf (bands[i]);
    const auto highClass = [] (double share) { return share >= brightShare ? 1 : share < dullShare ? -1 : 0; };
    const auto highText = percent (high, highClass) + " above 2 kHz";
    if (highClass (high) > 0)
        clauses.push_back ({"bright, " + highText, dropHighShare});
    else if (highClass (high) < 0)
        clauses.push_back ({"dull, " + highText, dropHighShare});
    else
        clauses.push_back ({highText, dropHighShare});

    // The strongest bump and dip among the inner bands, by energy per octave vs the mean of the two neighbours. A
    // bump must be a local peak (above both neighbours) and a dip a local valley (below both): the edge band of a
    // steep roll-off (low-pass, high-pass) sits between a loud and an almost empty neighbour and is neither.
    std::optional<std::pair<std::size_t, double>> bump;
    std::optional<std::pair<std::size_t, double>> dip;
    for (std::size_t i = 1; i + 1 < bands.size(); ++i)
    {
        const auto below = perOctaveDb (i - 1, bands);
        const auto above = perOctaveDb (i + 1, bands);
        const auto own = perOctaveDb (i, bands);
        const auto difference = own - 0.5 * (below + above);
        if (own > below && own > above && difference >= bumpDb && (!bump || difference > bump->second))
            bump = std::pair{i, difference};
        if (own < below && own < above && difference <= -dipDb && (!dip || difference < dip->second))
            dip = std::pair{i, difference};
    }
    if (bump)
        clauses.push_back ({std::string (spectralBands[bump->first].name) + " bump " +
                                formatFixed (bump->second, 1, true) + " dB/oct (" +
                                std::string (bumpHint (bump->first)) + ")",
                            dropBump});
    if (dip)
        clauses.push_back ({std::string (spectralBands[dip->first].name) + " dip " + formatFixed (dip->second, 1) +
                                " dB/oct (" + std::string (dipHint (dip->first)) + ")",
                            dropDip});

    // Energy outside the bands (DC offset, rumble below 20 Hz, ultrasonics).
    if (spectrum.totalPower > 0.0)
    {
        const auto outside = std::clamp (1.0 - spectrum.bandTotalPower / spectrum.totalPower, 0.0, 1.0);
        if (outside >= outsideShare)
            clauses.push_back ({percent (outside) + " outside 20 Hz-20 kHz (DC, rumble or ultrasonics)", dropOutside});
    }

    return {"Spectrum: ", std::move (clauses), "; "};
}

Sentence stereoSentence (const LevelStats& levels)
{
    if (levels.channels.size() < 2)
        return {"Stereo: ", {{"mono (one channel)"}}, ""};

    const auto& left = levels.channels[0];
    const auto& right = levels.channels[1];
    const auto leftSilent = left.samplePeakDb < silentPeakDb;
    const auto rightSilent = right.samplePeakDb < silentPeakDb;
    if (leftSilent != rightSilent)
        return {
            "Stereo: ", {{std::string ("only the ") + (leftSilent ? "right" : "left") + " channel has signal"}}, ""};

    const auto widthClass = [] (double value)
    {
        return value >= monoCorrelation       ? 4
               : value >= moderateCorrelation ? 3
               : value >= wideCorrelation     ? 2
               : value >= 0.0                 ? 1
                                              : 0;
    };
    const auto correlation = formatInClass (levels.correlation, 2, widthClass);
    std::string text;
    if (widthClass (levels.correlation) == 4)
        text += "practically mono (correlation " + correlation + ")";
    else if (widthClass (levels.correlation) == 3)
        text += "moderate width (correlation " + correlation + ")";
    else if (widthClass (levels.correlation) == 2)
        text += "wide (correlation " + correlation + ")";
    else if (widthClass (levels.correlation) == 1)
        text += "very wide (correlation " + correlation + "), check mono compatibility";
    else
        text += "out of phase (correlation " + correlation + "), loses energy in mono";

    const auto difference = left.rmsDb - right.rmsDb;
    const auto balance = std::abs (difference) >= balanceDb
                             ? std::string (difference > 0.0 ? "left " : "right ") +
                                   formatFixed (std::abs (difference), 1) + " dB louder than " +
                                   (difference > 0.0 ? "right" : "left")
                             : std::string ("balanced");
    return {"Stereo: ", {{text}, {balance, dropBalance}}, "; "};
}

std::string silentDescription (const LevelStats& levels)
{
    std::string text = isFloor (levels.samplePeakDb) ? "Silent: digital silence (every sample is 0)."
                                                     : "Silent: sample peak " + formatFixed (levels.samplePeakDb, 1) +
                                                           " dBFS, below " + threshold (silentPeakDb) + " dBFS.";
    if (levels.clippedSamples > 0)
        text += " " + std::to_string (levels.clippedSamples) + " samples are not finite (NaN or infinite).";
    return text + " Check that the range covers clips and that the instruments, devices and faders produce sound.";
}
} // namespace

std::string formatFixed (double value, int decimals, bool plusSign)
{
    decimals = std::clamp (decimals, 0, 3);
    if (!std::isfinite (value))
        value = 0.0;
    value = std::clamp (value, -1e9, 1e9);
    std::int64_t scale = 1;
    for (int i = 0; i < decimals; ++i)
        scale *= 10;
    const auto scaled = std::llround (value * static_cast<double> (scale));
    const auto magnitude = static_cast<std::uint64_t> (scaled < 0 ? -scaled : scaled);
    // Integer to_string uses no locale-dependent grouping or decimal point.
    std::string text = std::to_string (magnitude / static_cast<std::uint64_t> (scale));
    if (decimals > 0)
    {
        auto fraction = std::to_string (magnitude % static_cast<std::uint64_t> (scale));
        text += "." + std::string (static_cast<std::size_t> (decimals) - fraction.size(), '0') + fraction;
    }
    if (scaled < 0)
        return "-" + text;
    if (scaled > 0 && plusSign)
        return "+" + text;
    return text;
}

std::string describeAnalysis (const LevelStats& levels, const SpectrumStats& spectrum)
{
    if (levels.samplePeakDb < silentPeakDb)
        return silentDescription (levels);

    const std::array<Sentence, 4> sentences{loudnessSentence (levels), peakSentence (levels),
                                            spectrumSentence (spectrum), stereoSentence (levels)};
    std::string text;
    for (int dropUpTo = 0; dropUpTo <= lastDropOrder; ++dropUpTo)
    {
        text.clear();
        for (const auto& sentence : sentences)
            text += (text.empty() ? "" : " ") + sentence.render (dropUpTo);
        if (text.size() <= maxLength)
            return text;
    }
    // Unreachable for any input (the mandatory clauses are far shorter; unit-tested): a hard guarantee anyway.
    return text.substr (0, maxLength);
}

std::string describeAnalysisRules()
{
    const auto t = [] (double value) { return threshold (value); };
    return "Rules: silent when the sample peak is below " + t (silentPeakDb) +
           " dBFS. Integrated loudness: very loud above " + t (veryLoudLufs) + " LUFS, loud above " + t (loudLufs) +
           ", about the -14 LUFS streaming level above " + t (streamingLufs) + ", moderate above " + t (moderateLufs) +
           ", quiet above " + t (quietLufs) + ", else very quiet. Crest factor below " + t (denseCrestDb) +
           " dB: dense, heavily compressed; above " + t (dynamicCrestDb) +
           " dB: punchy, very dynamic. Clipping when clippedSamples > 0; a true peak above " + t (truePeakCeilingDb) +
           " dBTP comes with the reduction that reaches it (at least 0.1 dB); if the sample peak is below 0 dBFS, "
           "the clipped samples are NaN or infinite and are named so, without level advice. Numbers get extra decimals "
           "when needed to agree with their class. "
           "Bass-heavy when bass is at least " +
           t (bassHeavyDb) + " dB above mid, thin low end when at least " + t (thinLowEndDb) +
           " dB below; bright from " + t (100.0 * brightShare) +
           "% of the 20 Hz-20 kHz energy above 2 kHz, dull below " + t (100.0 * dullShare) + "%" +
           "; a bump/dip is an inner band (bass to presence) whose energy per octave (relativeDb minus 10 log10 of its "
           "width in octaves; reported as dB/oct vs neighbours) is at least " +
           t (bumpDb) + " dB above / " + t (dipDb) +
           " dB below the mean of its two neighbours and above / below both of them (the strongest of each is "
           "named); energy outside 20 Hz-20 kHz "
           "is named from " +
           t (100.0 * outsideShare) + "% of the total. Stereo correlation: practically mono from " +
           t (monoCorrelation) + ", moderate width from " + t (moderateCorrelation) + ", wide from " +
           t (wideCorrelation) + ", very wide from 0, out of phase below 0; a left/right RMS difference of " +
           t (balanceDb) + " dB or more is named.";
}
} // namespace vibe::analysis
