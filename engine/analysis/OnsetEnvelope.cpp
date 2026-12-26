#include "vibe/analysis/OnsetEnvelope.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace vibe::analysis
{
namespace
{
constexpr double framesPerSecond = 200.0;
constexpr double lowestBandHz = 40.0;
constexpr double highestBandHz = 16000.0;
/** Sounds this far below the loudest one, or below about -80 dBFS, do not count. */
constexpr double floorBelowLoudest = 1.0e-5; // -50 dB
/** Frames this far below the loudest of the recording count as silence. */
constexpr double silentBelowLoudest = 1.0e-4; // -40 dB
constexpr double absoluteFloor = 1.0e-8;
constexpr double loudestDecayDbPerSecond = 1.0;
/** A band's level is compared with its level this many frames before. */
constexpr std::size_t lag = 2;

/** The power of two whose length is closest to 21 ms (1024 at 44.1 and 48 kHz). */
int fftOrder (double sampleRate)
{
    return std::clamp (static_cast<int> (std::lround (std::log2 (sampleRate * 0.0215))), 6, 14);
}

int binAt (double frequency, double binWidth)
{
    return static_cast<int> (std::lround (frequency / binWidth));
}
} // namespace

OnsetAnalyser::OnsetAnalyser (double rate, int numChannels)
    : sampleRate (rate)
    , stereo (numChannels > 1)
    , hop (std::max (1, static_cast<int> (std::lround (rate / framesPerSecond))))
    , fft (fftOrder (rate))
{
    const auto size = fft.size();
    window.resize (static_cast<std::size_t> (size));
    double sum = 0.0;
    for (int i = 0; i < size; ++i)
    {
        const auto value = 0.5 - 0.5 * std::cos (2.0 * std::numbers::pi * (i + 0.5) / size);
        window[static_cast<std::size_t> (i)] = static_cast<float> (value);
        sum += value;
    }
    for (auto& value : window)
        value = static_cast<float> (value * 2.0 / sum); // a full scale sine has the energy 1

    // Bands of a third of an octave, at least one bin wide.
    const auto binWidth = sampleRate / size;
    const auto lastBin = std::min (size / 2 - 1, binAt (highestBandHz, binWidth));
    int bin = 1;
    for (double top = lowestBandHz * std::cbrt (2.0); bin <= lastBin; top *= std::cbrt (2.0))
    {
        const auto end = std::min (lastBin, binAt (top, binWidth));
        if (end < bin)
            continue;
        bands.push_back ({bin, end, top <= 210.0 ? 0u : top <= 2100.0 ? 1u : 2u});
        ++bandsInRange[bands.back().range];
        bin = end + 1;
    }

    previous.assign (lag, std::vector<double> (bands.size(), 0.0)); // silence before the start
    input.assign (2 * static_cast<std::size_t> (size), 0.0f);
    spectrum.assign (2 * static_cast<std::size_t> (size), 0.0f);
    // Frame 0 is centred on the first sample; what is before it counts as silence.
    untilNextFrame = size / 2;
    envelope.framesPerSecond = sampleRate / hop;
}

void OnsetAnalyser::push (float left, float right)
{
    input[writePosition] = std::isfinite (left) ? left : 0.0f;
    input[writePosition + 1] = std::isfinite (right) ? right : 0.0f;
    writePosition = (writePosition + 2) % input.size();
    if (--untilNextFrame == 0)
    {
        analyseFrame();
        untilNextFrame = hop;
    }
}

void OnsetAnalyser::process (const float* const* channels, int numSamples)
{
    for (int i = 0; i < numSamples; ++i)
        push (channels[0][i], stereo ? channels[1][i] : 0.0f);
    samples += numSamples;
}

void OnsetAnalyser::analyseFrame()
{
    const auto size = static_cast<std::size_t> (fft.size());
    for (std::size_t i = 0, from = writePosition; i < size; ++i, from = (from + 2) % input.size())
    {
        spectrum[2 * i] = input[from] * window[i];
        spectrum[2 * i + 1] = input[from + 1] * window[i];
    }
    // Both channels in one transform: bins k and size - k hold the sum of the two channels' energies.
    fft.performForwardTransform (spectrum.data());

    energies.clear();
    double loudestNow = 0.0;
    for (const auto& band : bands)
    {
        double energy = 0.0;
        for (auto k = static_cast<std::size_t> (band.firstBin); k <= static_cast<std::size_t> (band.lastBin); ++k)
            for (const auto bin : {k, size - k})
                energy += static_cast<double> (spectrum[2 * bin]) * spectrum[2 * bin] +
                          static_cast<double> (spectrum[2 * bin + 1]) * spectrum[2 * bin + 1];
        energy *= 0.5;
        loudestNow = std::max (loudestNow, energy);
        energies.push_back (energy);
    }
    loudest *= std::pow (10.0, -0.1 * loudestDecayDbPerSecond / envelope.framesPerSecond);
    loudest = std::max (loudest, loudestNow);
    loudestEver = std::max (loudestEver, loudestNow);
    loudestInFrame.push_back (static_cast<float> (loudestNow));
    const auto floor = std::max (absoluteFloor, loudest * floorBelowLoudest);

    // Both levels above the same floor, which may just have moved.
    std::array<double, 3> rises{};
    for (std::size_t band = 0; band < energies.size(); ++band)
        rises[bands[band].range] +=
            std::max (0.0, 10.0 * std::log10 ((energies[band] + floor) / (previous.front()[band] + floor)));
    double sum = 0.0;
    for (std::size_t range = 0; range < rises.size(); ++range)
    {
        sum += rises[range];
        envelope.ranges[range].push_back (static_cast<float> (rises[range] / std::max (1, bandsInRange[range])));
    }
    std::rotate (previous.begin(), previous.begin() + 1, previous.end());
    std::swap (previous.back(), energies);
    envelope.strength.push_back (
        static_cast<float> (sum / static_cast<double> (std::max<std::size_t> (1, bands.size()))));
}

OnsetEnvelope OnsetAnalyser::finish()
{
    envelope.lengthSeconds = static_cast<double> (samples) / sampleRate;
    const auto frames = static_cast<std::size_t> (std::ceil (envelope.lengthSeconds * envelope.framesPerSecond));
    while (samples > 0 && envelope.strength.size() < frames) // the last frames reach beyond the end
        push (0.0f, 0.0f);
    for (std::size_t frame = 0; frame < loudestInFrame.size(); ++frame)
        if (loudestInFrame[frame] < loudestEver * silentBelowLoudest)
        {
            envelope.strength[frame] = 0.0f;
            for (auto& range : envelope.ranges)
                range[frame] = 0.0f;
        }
    return std::move (envelope);
}
} // namespace vibe::analysis
