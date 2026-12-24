#pragma once

#include <span>
#include <string>
#include <vector>

namespace vibe::analysis
{
/** What an agent needs to compare one drum of a kit with the same drum of another kit. */
struct DrumMeasurement
{
    double frequencyHz = 0.0; ///< see describeDrumKit(); 0 for silence
    double lengthMs = 0.0;    ///< time until 99 % of the energy has passed
    double peakDb = 0.0;      ///< sample peak in dBFS, levelFloorDb for silence
};

/** Measures one hit that starts at the first sample. `tonal`: the frequency is the strongest one (interpolated between
    the FFT bins), otherwise the centre of the spectrum. */
[[nodiscard]] DrumMeasurement measureDrumHit (const std::vector<float>& mono, double sampleRate, bool tonal);

/** One sentence about the drums of the drum synth, for analysis.audition (T-145): frequency, length and peak of a hit
    at full velocity, for each drum. `hits`: one hit per drum in the order of audio::Drum
    (BuiltinDrumSynthPlugin::renderHit). Kick and toms are given by their pitch, the other drums by the centre of their
    spectrum. */
[[nodiscard]] std::string describeDrumKit (std::span<const std::vector<float>> hits, double sampleRate);
} // namespace vibe::analysis
