#include "vibe/analysis/DrumKitDescription.h"

#include "vibe/analysis/AnalysisDescription.h"
#include "vibe/analysis/LevelStats.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/audio/BuiltinDrumSynth.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace vibe::analysis
{
namespace
{
/** Quieter hits are called silent (a drum turned down to the lowest volume). */
constexpr double silentHitDb = -60.0;

struct DrumName
{
    std::string_view name;
    bool tonal = false;
};

/** In the order of audio::Drum. */
constexpr std::array<DrumName, audio::numDrums> drumNames{{{"kick", true},
                                                           {"snare"},
                                                           {"clap"},
                                                           {"closed hat"},
                                                           {"open hat"},
                                                           {"low tom", true},
                                                           {"high tom", true},
                                                           {"cymbal"}}};

/** The strongest frequency, between the bins by a parabola through the levels around the highest one. */
double strongestHz (const SpectrumStats& spectrum)
{
    const auto& power = spectrum.powerSpectrum;
    const auto top = std::max_element (power.begin(), power.end());
    const auto bin = static_cast<double> (top - power.begin());
    if (top == power.begin() || top + 1 == power.end() || !(top[-1] > 0.0) || !(top[1] > 0.0))
        return bin * spectrum.binWidthHz;
    const auto below = std::log (top[-1]);
    const auto centre = std::log (*top);
    const auto above = std::log (top[1]);
    const auto curvature = below - 2.0 * centre + above;
    const auto offset = curvature < 0.0 ? 0.5 * (below - above) / curvature : 0.0;
    return (bin + offset) * spectrum.binWidthHz;
}

std::string frequencyText (double hz)
{
    return hz < 1000.0 ? formatFixed (hz, 0) + " Hz" : formatFixed (hz / 1000.0, 1) + " kHz";
}
} // namespace

DrumMeasurement measureDrumHit (const std::vector<float>& mono, double sampleRate, bool tonal)
{
    double energy = 0.0;
    float peak = 0.0f;
    for (const auto sample : mono)
    {
        energy += static_cast<double> (sample) * static_cast<double> (sample);
        peak = std::max (peak, std::abs (sample));
    }
    if (!(energy > 0.0))
        return {0.0, 0.0, levelFloorDb};

    DrumMeasurement result;
    result.peakDb = std::max (levelFloorDb, 20.0 * std::log10 (static_cast<double> (peak)));

    double passed = 0.0;
    std::size_t length = 0;
    while (length < mono.size() && passed < 0.99 * energy)
    {
        passed += static_cast<double> (mono[length]) * static_cast<double> (mono[length]);
        ++length;
    }
    result.lengthMs = 1000.0 * static_cast<double> (length) / sampleRate;

    // Half a window of silence on both sides: the analysis windows would otherwise fade the attack in and hide it.
    const auto half = static_cast<std::size_t> (spectrumFftSize (sampleRate) / 2);
    std::vector<float> padded (half, 0.0f);
    padded.insert (padded.end(), mono.begin(), mono.end());
    padded.insert (padded.end(), half, 0.0f);
    const float* channel = padded.data();
    const auto spectrum =
        measureSpectrum (std::span (&channel, 1), static_cast<std::int64_t> (padded.size()), sampleRate);
    result.frequencyHz = tonal ? strongestHz (spectrum) : spectrum.centroidHz;
    return result;
}

std::string describeDrumKit (std::span<const std::vector<float>> hits, double sampleRate)
{
    std::string text =
        "Drums at full velocity (kick and toms: pitch, others: centre of the spectrum; time until 99% of "
        "the energy has passed; sample peak): ";
    for (std::size_t i = 0; i < std::min (hits.size(), drumNames.size()); ++i)
    {
        const auto drum = measureDrumHit (hits[i], sampleRate, drumNames[i].tonal);
        text += (i > 0 ? "; " : "") + std::string (drumNames[i].name) + " ";
        if (drum.peakDb < silentHitDb)
            text += "silent";
        else
            text += frequencyText (drum.frequencyHz) + ", " + formatFixed (drum.lengthMs, 0) + " ms, " +
                    formatFixed (drum.peakDb, 1, true) + " dBFS";
    }
    return text + ".";
}
} // namespace vibe::analysis
