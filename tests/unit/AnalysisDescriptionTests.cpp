// T-064: rule-based English description of analysis results (vibe::analysis::describeAnalysis).
// AC1: fixture stats map to the expected phrases (table test).
// AC2: the same input always gives the same text (also under a different global locale).
// AC3: the description of every fixture is at most 600 characters.
// Also: 2-5 sentences, ASCII only, locale-independent number formatting, and the thresholds listed in the schema
// description of analysis.analyze's `description` field match the constants in code.

#include "vibe/analysis/AnalysisDescription.h"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <clocale>
#include <cmath>
#include <fstream>
#include <locale>
#include <random>
#include <limits>
#include <string>
#include <vector>

using vibe::analysis::describeAnalysis;
using vibe::analysis::formatFixed;
using vibe::analysis::levelFloorDb;
using vibe::analysis::LevelStats;
using vibe::analysis::SpectrumStats;

namespace
{
/** Band relativeDb values sub, bass, lowMid, mid, upperMid, presence, air. */
using Bands = std::array<double, 7>;

/** A plain, unremarkable mix: bass 2.5 dB above mid, ~13 % of the energy above 2 kHz, no bump or dip. */
constexpr Bands balancedBands{-12.0, -4.5, -8.0, -7.0, -12.0, -16.0, -14.0};

/** No energy in any band. */
constexpr Bands silentBands{levelFloorDb, levelFloorDb, levelFloorDb, levelFloorDb,
                            levelFloorDb, levelFloorDb, levelFloorDb};

LevelStats makeLevels (double integratedLufs = -16.0)
{
    LevelStats levels;
    levels.integratedLufs = integratedLufs;
    levels.maxShortTermLufs = integratedLufs + 2.0;
    levels.maxMomentaryLufs = integratedLufs + 3.0;
    levels.loudnessRangeLu = 5.0;
    levels.samplePeakDb = -3.4;
    levels.truePeakDb = -3.2;
    levels.crestFactorDb = 11.0;
    levels.clippedSamples = 0;
    levels.correlation = 0.8;
    levels.channels = {{-3.4, -3.2, -15.0}, {-3.6, -3.5, -15.5}};
    return levels;
}

/** A spectrum whose bands have the given relativeDb (levelFloorDb = no energy); `outside` is the share of the
    total power outside 20 Hz-20 kHz. */
SpectrumStats makeSpectrum (const Bands& relativeDb = balancedBands, double outside = 0.0)
{
    SpectrumStats spectrum;
    spectrum.bandTotalPower = 0.0;
    for (std::size_t i = 0; i < relativeDb.size(); ++i)
    {
        auto& band = spectrum.bands[i];
        band.name = vibe::analysis::spectralBands[i].name;
        band.lowHz = vibe::analysis::spectralBands[i].lowHz;
        band.highHz = vibe::analysis::spectralBands[i].highHz;
        band.relativeDb = relativeDb[i];
        band.power = relativeDb[i] <= levelFloorDb ? 0.0 : 0.1 * std::pow (10.0, relativeDb[i] / 10.0);
        spectrum.bandTotalPower += band.power;
    }
    spectrum.totalPower = spectrum.bandTotalPower / (1.0 - outside);
    spectrum.centroidHz = spectrum.totalPower > 0.0 ? 900.0 : 0.0;
    spectrum.rolloffHz = spectrum.totalPower > 0.0 ? 4000.0 : 0.0;
    return spectrum;
}

LevelStats silentLevels()
{
    LevelStats levels; // every level at the floor
    levels.channels = {{}, {}};
    return levels;
}

struct Fixture
{
    std::string name;
    LevelStats levels;
    SpectrumStats spectrum;
    std::vector<std::string> contains;
    std::vector<std::string> excludes;
};

template <typename Change>
LevelStats levelsWith (Change&& change)
{
    auto levels = makeLevels();
    change (levels);
    return levels;
}

std::vector<Fixture> fixtures()
{
    std::vector<Fixture> list;
    const auto add = [&list] (std::string name, LevelStats levels, SpectrumStats spectrum,
                              std::vector<std::string> contains, std::vector<std::string> excludes = {})
    { list.push_back ({std::move (name), std::move (levels), std::move (spectrum), contains, excludes}); };

    // --- AC1 rows -------------------------------------------------------------------------------------------------
    add ("clipping > 0 mentions clipping",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.clippedSamples = 120;
                 l.samplePeakDb = 0.8;
                 l.truePeakDb = 1.4;
             }),
         makeSpectrum(),
         {"Clipping: 120 samples at or above 0 dBFS", "true peak +1.4 dBTP", "lower the level by 2.4 dB for -1 dBTP"});
    add ("one clipped sample mentions clipping",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.clippedSamples = 1;
                 l.samplePeakDb = 0.0;
                 l.truePeakDb = 0.0;
             }),
         makeSpectrum(), {"Clipping: 1 samples"});
    add ("no clipped samples does not mention clipping", makeLevels(), makeSpectrum(),
         {"Peaks: sample -3.4 dBFS, true -3.2 dBTP, no clipped samples."}, {"lipping"});
    add ("integrated -8.2 LUFS is very loud", makeLevels (-8.2), makeSpectrum(),
         {"Integrated loudness -8.2 LUFS (very loud)"});
    add ("integrated -8.99 LUFS is very loud", makeLevels (-8.99), makeSpectrum(), {"(very loud)"});
    add ("integrated -9 LUFS is not very loud", makeLevels (-9.0), makeSpectrum(), {"-9.0 LUFS (loud)"}, {"very loud"});
    add ("bass 6 dB above mid is bass-heavy", makeLevels(),
         makeSpectrum ({-12.0, -2.0, -9.0, -8.0, -13.0, -16.0, -14.0}), {"bass-heavy, bass 6.0 dB above mid"});
    add ("bass 9 dB above mid is bass-heavy", makeLevels(),
         makeSpectrum ({-12.0, -1.0, -8.0, -10.0, -13.0, -16.0, -14.0}), {"bass-heavy, bass 9.0 dB above mid"});
    add ("bass 5.9 dB above mid is not bass-heavy", makeLevels(),
         makeSpectrum ({-12.0, -2.1, -9.0, -8.0, -13.0, -16.0, -14.0}), {"bass 5.9 dB above mid"}, {"bass-heavy"});
    add ("silence is silent", silentLevels(), makeSpectrum (silentBands),
         {"Silent: digital silence (every sample is 0).", "Check that the range covers clips"},
         {"LUFS", "Spectrum", "Stereo"});
    add ("a sample peak below -90 dBFS is silent",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.samplePeakDb = -95.04;
                 l.truePeakDb = -94.9;
                 l.integratedLufs = levelFloorDb;
             }),
         makeSpectrum(), {"Silent: sample peak -95.0 dBFS, below -90 dBFS."});
    add ("a sample peak of -90 dBFS is not silent",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.samplePeakDb = -90.0;
                 l.truePeakDb = -89.9;
             }),
         makeSpectrum(), {"Integrated loudness"}, {"ilent"});

    // --- Other rules ----------------------------------------------------------------------------------------------
    add ("loudness classes: loud", makeLevels (-11.0), makeSpectrum(), {"-11.0 LUFS (loud)"});
    add ("loudness classes: streaming level", makeLevels (-14.0), makeSpectrum(),
         {"-14.0 LUFS (about the -14 LUFS streaming level)"});
    add ("loudness classes: moderate", makeLevels (-18.0), makeSpectrum(), {"-18.0 LUFS (moderate)"});
    add ("loudness classes: quiet", makeLevels (-30.0), makeSpectrum(), {"-30.0 LUFS (quiet)"});
    add ("loudness classes: very quiet", makeLevels (-40.0), makeSpectrum(), {"-40.0 LUFS (very quiet)"});
    add ("short material: no integrated loudness, no loudness range",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.integratedLufs = levelFloorDb;
                 l.maxShortTermLufs = levelFloorDb;
                 l.maxMomentaryLufs = levelFloorDb;
                 l.loudnessRangeLu = 0.0;
             }),
         makeSpectrum(),
         {"No integrated loudness (under 400 ms or below the -70 LUFS gate), channel RMS up to -15.0 dBFS"},
         {"loudness range"});
    add ("crest factor below 8 dB is dense", levelsWith ([] (LevelStats& l) { l.crestFactorDb = 6.1; }), makeSpectrum(),
         {"crest factor 6.1 dB (dense, heavily compressed)"});
    add ("crest factor above 15 dB is dynamic", levelsWith ([] (LevelStats& l) { l.crestFactorDb = 17.25; }),
         makeSpectrum(), {"crest factor 17.3 dB (punchy, very dynamic)"});
    add ("loudness range is reported", levelsWith ([] (LevelStats& l) { l.loudnessRangeLu = 7.84; }), makeSpectrum(),
         {"(moderate dynamics), loudness range 7.8 LU."});
    add ("inter-sample peaks above 0 dBTP",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.samplePeakDb = -0.1;
                 l.truePeakDb = 0.4;
             }),
         makeSpectrum(),
         {"No clipped samples, but inter-sample peaks reach +0.4 dBTP (sample peak -0.1 dBFS); lower the level by "
          "1.4 dB for -1 dBTP."},
         {"lipping"});
    add ("true peak just under 0 dBTP has little headroom",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.samplePeakDb = -0.7;
                 l.truePeakDb = -0.5;
             }),
         makeSpectrum(), {"true peak -0.5 dBTP leaves under 1 dB of headroom (lower the level by 0.5 dB"});
    // Review finding 2: a true peak just above the ceiling asks for at least 0.1 dB.
    add ("true peak just above -1 dBTP asks for at least 0.1 dB",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.samplePeakDb = -1.2;
                 l.truePeakDb = -0.97;
             }),
         makeSpectrum(), {"(lower the level by 0.1 dB for -1 dBTP)"}, {"by 0.0 dB"});
    // Review finding 3: clipped samples with every finite sample below 0 dBFS are NaN or infinite.
    add ("non-finite samples are not called clipping",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.clippedSamples = 3;
                 l.samplePeakDb = -1.5;
                 l.truePeakDb = -1.0;
             }),
         makeSpectrum(), {"Not finite: 3 samples are NaN or infinite (a device or plugin output error"},
         {"Clipping", "lower the level by", "at or above 0 dBFS"});
    // Review finding 4: the printed number agrees with its class.
    add ("integrated -8.96 LUFS prints in its class", makeLevels (-8.96), makeSpectrum(), {"-8.96 LUFS (very loud)"},
         {"-9.0 "});
    add ("integrated -9.04 LUFS prints in its class", makeLevels (-9.04), makeSpectrum(), {"-9.0 LUFS (loud)"});
    add ("bass 5.96 dB above mid prints in its class", makeLevels(),
         makeSpectrum ({-12.0, -2.04, -9.0, -8.0, -13.0, -16.0, -14.0}), {"bass 5.96 dB above mid"}, {"bass-heavy"});
    add ("crest factor 7.97 dB prints in its class", levelsWith ([] (LevelStats& l) { l.crestFactorDb = 7.97; }),
         makeSpectrum(), {"crest factor 7.97 dB (dense, heavily compressed)"});
    add ("correlation 0.948 prints in its class", levelsWith ([] (LevelStats& l) { l.correlation = 0.948; }),
         makeSpectrum(), {"moderate width (correlation 0.948)"});
    add ("thin low end", makeLevels(), makeSpectrum ({-20.0, -10.0, -8.0, -5.0, -9.0, -13.0, -12.0}),
         {"thin low end, bass 5.0 dB below mid"});
    add ("bright", makeLevels(), makeSpectrum ({-15.0, -9.0, -9.0, -5.0, -7.0, -9.0, -8.0}),
         {"most energy in mid 500 Hz-2 kHz", "bright, "});
    add ("dull", makeLevels(), makeSpectrum ({-10.0, -3.0, -6.0, -6.0, -25.0, -30.0, -30.0}),
         {"dull, 0.5% above 2 kHz"});
    add ("bump in the low mids", makeLevels(), makeSpectrum ({-12.0, -5.0, -2.0, -9.0, -14.0, -17.0, -15.0}),
         {"most energy in lowMid 250-500 Hz", "lowMid bump +", "dB/oct (muddy)"});
    add ("dip in the upper mids", makeLevels(), makeSpectrum ({-12.0, -4.5, -8.0, -7.0, -28.0, -16.0, -14.0}),
         {"upperMid dip -", "dB/oct (less clarity)"});
    // Review finding 1: a bump/dip is a local peak/valley; the edge band of a steep roll-off is neither.
    add ("low-passed spectrum has no bump or dip", makeLevels(),
         makeSpectrum ({-12.0, -3.0, -6.0, -6.0, -15.0, -35.0, -60.0}), {"most energy in bass"}, {"bump", "dip"});
    add ("steeply low-passed spectrum is dull without a presence bump", makeLevels(),
         makeSpectrum ({-12.0, -3.0, -6.0, -6.0, -20.0, -35.0, -80.0}), {"dull, "}, {"bump", "dip", "harsh"});
    add ("high-passed hi-hat has no bump or dip", makeLevels(),
         makeSpectrum ({levelFloorDb, levelFloorDb, -60.0, -35.0, -15.0, -8.0, -2.0}), {"most energy in air", "bright"},
         {"bump", "dip", "harsh"});
    add ("high-passed hi-hat with an empty lowMid has no bump or dip", makeLevels(),
         makeSpectrum ({levelFloorDb, levelFloorDb, levelFloorDb, -40.0, -18.0, -10.0, -1.5}), {"bright"},
         {"bump", "dip"});
    add ("genuine mid bump", makeLevels(), makeSpectrum ({-15.0, -9.0, -12.0, -1.0, -14.0, -20.0, -18.0}),
         {"mid bump +", "dB/oct (boxy)"}, {"dip"});
    add ("genuine lowMid dip", makeLevels(), makeSpectrum ({-4.0, -3.0, -25.0, -8.0, -10.0, -14.0, -12.0}),
         {"lowMid dip -", "dB/oct (thin)"}, {"bump"});
    add ("energy outside 20 Hz-20 kHz", makeLevels(), makeSpectrum (balancedBands, 0.25),
         {"25% outside 20 Hz-20 kHz (DC, rumble or ultrasonics)"});
    add ("no energy in the bands", makeLevels(), makeSpectrum (silentBands),
         {"Spectrum: no energy between 20 Hz and 20 kHz."});
    add ("practically mono", levelsWith ([] (LevelStats& l) { l.correlation = 1.0; }), makeSpectrum(),
         {"Stereo: practically mono (correlation 1.00); balanced."});
    add ("moderate width", makeLevels(), makeSpectrum(), {"Stereo: moderate width (correlation 0.80); balanced."});
    add ("wide", levelsWith ([] (LevelStats& l) { l.correlation = 0.35; }), makeSpectrum(),
         {"Stereo: wide (correlation 0.35)"});
    add ("very wide", levelsWith ([] (LevelStats& l) { l.correlation = 0.05; }), makeSpectrum(),
         {"very wide (correlation 0.05), check mono compatibility"});
    add ("out of phase", levelsWith ([] (LevelStats& l) { l.correlation = -0.35; }), makeSpectrum(),
         {"out of phase (correlation -0.35), loses energy in mono"});
    add ("unbalanced", levelsWith ([] (LevelStats& l) { l.channels[1].rmsDb = -19.2; }), makeSpectrum(),
         {"; left 4.2 dB louder than right."});
    add ("one channel only",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.correlation = 0.0;
                 l.channels[0] = {levelFloorDb, levelFloorDb, levelFloorDb};
             }),
         makeSpectrum(), {"Stereo: only the right channel has signal."}, {"ilent"});
    add ("mono buffer", levelsWith ([] (LevelStats& l) { l.channels.resize (1); }), makeSpectrum(),
         {"Stereo: mono (one channel)."});

    // Every rule at once with long numbers: the longest description the rules can produce.
    auto worst = levelsWith (
        [] (LevelStats& l)
        {
            l.integratedLufs = levelFloorDb; // the longer loudness wording
            l.maxShortTermLufs = -100.0;
            l.crestFactorDb = 123.45;
            l.loudnessRangeLu = 123.45;
            l.clippedSamples = 57600000; // 10 minutes of stereo at 48 kHz
            l.samplePeakDb = 100.0;
            l.truePeakDb = 123.45;
            l.correlation = -0.99;
            l.channels = {{100.0, 123.45, 99.99}, {-80.0, -80.0, -159.99}};
        });
    add ("worst case: every clause", worst, makeSpectrum ({-1.5, -100.0, -2.0, -159.0, -3.0, -150.5, -100.5}, 0.999),
         // Mandatory clauses stay; optional ones (energy outside the bands first) give way to the 600 limit.
         {"No integrated loudness", "crest factor 123.5 dB", "Clipping: 57600000 samples", "most energy in sub",
          "bass-heavy", "out of phase (correlation -0.99)"},
         {"outside 20 Hz-20 kHz"});
    auto worstNotFinite = worst;
    worstNotFinite.samplePeakDb = -89.99;
    worstNotFinite.truePeakDb = -1e9;
    worstNotFinite.clippedSamples = std::numeric_limits<std::int64_t>::max();
    add ("worst case: non-finite samples", worstNotFinite,
         makeSpectrum ({-1.5, -100.0, -2.0, -159.0, -3.0, -150.5, -100.5}, 0.999),
         {"Not finite: 9223372036854775807 samples are NaN or infinite", "out of phase (correlation -0.99)"});
    add ("worst case: silence with non-finite samples",
         levelsWith (
             [] (LevelStats& l)
             {
                 l.samplePeakDb = -159.99;
                 l.clippedSamples = 57600000;
             }),
         makeSpectrum(), {"Silent: sample peak -160.0 dBFS", "57600000 samples are not finite"});
    return list;
}

std::size_t sentenceCount (const std::string& text)
{
    std::size_t count = 0;
    for (std::size_t i = 0; i + 1 < text.size(); ++i)
        if (text[i] == '.' && text[i + 1] == ' ')
            ++count;
    return count + (text.ends_with (".") ? 1 : 0);
}

void checkShape (const std::string& text)
{
    INFO (text);
    CHECK (text.size() <= vibe::analysis::describe::maxLength);
    CHECK (text.size() <= 600);
    CHECK (text.ends_with (".")); // whole sentences: optional clauses are dropped, nothing is cut
    CHECK (sentenceCount (text) >= 2);
    CHECK (sentenceCount (text) <= 5);
    for (const auto c : text)
        CHECK ((c >= 0x20 && c < 0x7f));
    CHECK (text.find ("nan") == std::string::npos);
    CHECK (text.find ("inf ") == std::string::npos);
}

/** A numpunct that would turn 1234.5 into "1.234,5" if anything used the global C++ locale. */
struct CommaDecimals : std::numpunct<char>
{
    char do_decimal_point() const override { return ','; }
    char do_thousands_sep() const override { return '.'; }
    std::string do_grouping() const override { return "\3"; }
};
} // namespace

TEST_CASE ("T-064 AC1 fixture stats map to the expected phrases", "[analysis][description]")
{
    for (const auto& fixture : fixtures())
    {
        const auto text = describeAnalysis (fixture.levels, fixture.spectrum);
        INFO (fixture.name << ": " << text);
        for (const auto& phrase : fixture.contains)
        {
            INFO ("expected phrase: " << phrase);
            CHECK (text.find (phrase) != std::string::npos);
        }
        for (const auto& phrase : fixture.excludes)
        {
            INFO ("unexpected phrase: " << phrase);
            CHECK (text.find (phrase) == std::string::npos);
        }
    }
}

TEST_CASE ("T-064 AC1 a typical mix reads as expected (full text)", "[analysis][description]")
{
    CHECK (describeAnalysis (makeLevels (-8.2), makeSpectrum()) ==
           "Integrated loudness -8.2 LUFS (very loud), crest factor 11.0 dB (moderate dynamics), loudness range 5.0 "
           "LU. Peaks: sample -3.4 dBFS, true -3.2 dBTP, no clipped samples. Spectrum: most energy in bass 60-250 Hz "
           "(35%); bass 2.5 dB above mid; 13% above 2 kHz. Stereo: moderate width (correlation 0.80); "
           "balanced.");
}

TEST_CASE ("T-064 AC2 the same input always gives the same text", "[analysis][description]")
{
    const auto list = fixtures();
    std::vector<std::string> first;
    for (const auto& fixture : list)
        first.push_back (describeAnalysis (fixture.levels, fixture.spectrum));

    // Again, from copies, in reverse order.
    for (std::size_t i = list.size(); i-- > 0;)
    {
        const auto copy = list[i];
        CHECK (describeAnalysis (copy.levels, copy.spectrum) == first[i]);
    }

    // Under a global C++ locale with ',' decimals and '.' grouping, and a German/Polish C locale when installed.
    const auto previous = std::locale::global (
        std::locale (std::locale::classic(), new CommaDecimals)); // NOLINT: std::locale owns the facet
    const std::string previousC = std::setlocale (LC_ALL, nullptr);
    for (const auto* name : {"de_DE.UTF-8", "pl_PL.UTF-8", "de_DE", "German_Germany.1252"})
        if (std::setlocale (LC_ALL, name) != nullptr)
            break;
    for (std::size_t i = 0; i < list.size(); ++i)
    {
        INFO (list[i].name << " with C locale " << std::setlocale (LC_ALL, nullptr));
        CHECK (describeAnalysis (list[i].levels, list[i].spectrum) == first[i]);
    }
    std::setlocale (LC_ALL, previousC.c_str());
    std::locale::global (previous);
}

TEST_CASE ("T-064 AC3 the description of every fixture is at most 600 characters", "[analysis][description]")
{
    for (const auto& fixture : fixtures())
    {
        INFO (fixture.name);
        checkShape (describeAnalysis (fixture.levels, fixture.spectrum));
    }

    // Random stats (fixed seed): every combination of the rules stays within the limits.
    std::mt19937 random (64);
    const auto uniform = [&random] (double low, double high)
    { return std::uniform_real_distribution<double> (low, high) (random); };
    std::size_t longest = 0;
    for (int i = 0; i < 5000; ++i)
    {
        auto levels = makeLevels (uniform (-170.0, 20.0));
        if (levels.integratedLufs < -150.0)
            levels.integratedLufs = levelFloorDb;
        levels.maxShortTermLufs = uniform (0.0, 1.0) < 0.2 ? levelFloorDb : uniform (-100.0, 20.0);
        levels.loudnessRangeLu = uniform (0.0, 200.0);
        levels.samplePeakDb = uniform (-170.0, 200.0);
        levels.truePeakDb = levels.samplePeakDb + uniform (0.0, 10.0);
        levels.crestFactorDb = uniform (0.0, 200.0);
        levels.clippedSamples = uniform (0.0, 1.0) < 0.5 ? 0 : static_cast<std::int64_t> (uniform (1.0, 1e8));
        levels.correlation = uniform (-1.0, 1.0);
        for (auto& channel : levels.channels)
            channel = {uniform (-170.0, 200.0), uniform (-170.0, 200.0), uniform (-170.0, 200.0)};
        Bands bands{};
        for (auto& band : bands)
            band = uniform (0.0, 1.0) < 0.2 ? levelFloorDb : uniform (-159.0, 0.0);
        const auto text = describeAnalysis (levels, makeSpectrum (bands, uniform (0.0, 0.999)));
        longest = std::max (longest, text.size());
        checkShape (text);
    }
    WARN ("T-064 AC3: longest random description " << longest << " characters");
}

TEST_CASE ("T-064 numbers are formatted without the locale", "[analysis][description]")
{
    CHECK (formatFixed (-8.25, 1) == "-8.3"); // llround: half away from zero (-82.5 -> -83)
    CHECK (formatFixed (1234.56, 1) == "1234.6");
    CHECK (formatFixed (-0.04, 1) == "0.0");
    CHECK (formatFixed (0.04, 1, true) == "0.0");
    CHECK (formatFixed (0.06, 1, true) == "+0.1");
    CHECK (formatFixed (0.05, 2) == "0.05");
    CHECK (formatFixed (-1.0, 0) == "-1");
    CHECK (formatFixed (std::nan (""), 1) == "0.0");
    CHECK (formatFixed (1e300, 0) == "1000000000");
}

TEST_CASE ("T-064 the schema description lists the same thresholds as the code", "[analysis][description][schema]")
{
    std::ifstream file (std::string (VIBE_SCHEMA_DIR) + "/commands/analysis.analyze.json");
    REQUIRE (file.good());
    const auto schema = nlohmann::json::parse (file);
    const auto& field = schema.at ("result").at ("properties").at ("description");
    CHECK (field.at ("type") == "string");
    const auto required = schema.at ("result").at ("required");
    CHECK (std::find (required.begin(), required.end(), "description") != required.end());

    const auto text = field.at ("description").get<std::string>();
    const auto rules = vibe::analysis::describeAnalysisRules();
    INFO ("schema: " << text);
    INFO ("code rules: " << rules);
    CHECK (text.find (rules) != std::string::npos);
    CHECK (text.find ("at most 600 characters") != std::string::npos);
}
