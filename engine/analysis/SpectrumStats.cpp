#include "vibe/analysis/SpectrumStats.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace vibe::analysis
{
namespace
{
constexpr int smallFftOrder = 13; // 8192
constexpr int largeFftOrder = 14; // 16384
constexpr double largeFftAboveRate = 48000.0;

int fftOrderFor (double sampleRate) noexcept
{
    return sampleRate > largeFftAboveRate ? largeFftOrder : smallFftOrder;
}

/** Hann window of `length` samples, w[n] = sin^2(pi (n + 0.5) / length): never 0 (a 1-sample window is 1) and, for
    a frame of N, w[n] + w[n + N/2] = 1 (constant overlap-add at 50 %). */
std::vector<float> makeHann (std::int64_t length)
{
    std::vector<float> window (static_cast<std::size_t> (length));
    for (std::int64_t n = 0; n < length; ++n)
    {
        const auto s = std::sin (std::numbers::pi * (static_cast<double> (n) + 0.5) / static_cast<double> (length));
        window[static_cast<std::size_t> (n)] = static_cast<float> (s * s);
    }
    return window;
}

double windowEnergy (const std::vector<float>& window) noexcept
{
    double sum = 0.0;
    for (const auto w : window)
        sum += static_cast<double> (w) * static_cast<double> (w);
    return sum;
}

double sanitize (float sample) noexcept
{
    return std::isfinite (sample) ? static_cast<double> (sample) : 0.0;
}

/** Interval [low, high] of bin k, clamped to [0, Nyquist]. */
struct BinInterval
{
    double low;
    double high;
};

BinInterval binInterval (std::size_t k, std::size_t numBins, double binWidthHz) noexcept
{
    const auto centre = static_cast<double> (k) * binWidthHz;
    const auto nyquist = static_cast<double> (numBins - 1) * binWidthHz;
    return {std::max (0.0, centre - 0.5 * binWidthHz), std::min (nyquist, centre + 0.5 * binWidthHz)};
}

double powerToRelativeDb (double power, double total) noexcept
{
    if (!(power > 0.0) || !(total > 0.0))
        return levelFloorDb;
    const auto db = 10.0 * std::log10 (power / total);
    return std::isfinite (db) ? std::max (levelFloorDb, db) : levelFloorDb;
}
} // namespace

int spectrumFftSize (double sampleRate) noexcept
{
    return 1 << fftOrderFor (sampleRate);
}

std::array<BandEnergy, spectralBands.size()> measureBands (std::span<const double> powerSpectrum, double binWidthHz)
{
    std::array<BandEnergy, spectralBands.size()> bands{};
    for (std::size_t b = 0; b < spectralBands.size(); ++b)
    {
        bands[b].name = spectralBands[b].name;
        bands[b].lowHz = spectralBands[b].lowHz;
        bands[b].highHz = spectralBands[b].highHz;
    }
    if (powerSpectrum.empty() || !(binWidthHz > 0.0) || !std::isfinite (binWidthHz))
        return bands;

    for (std::size_t k = 0; k < powerSpectrum.size(); ++k)
    {
        const auto power = powerSpectrum[k];
        if (!(power > 0.0) || !std::isfinite (power))
            continue;
        const auto [low, high] = binInterval (k, powerSpectrum.size(), binWidthHz);
        const auto width = high - low;
        if (!(width > 0.0))
            continue;
        for (std::size_t b = 0; b < spectralBands.size(); ++b)
        {
            const auto overlap = std::min (high, spectralBands[b].highHz) - std::max (low, spectralBands[b].lowHz);
            if (overlap > 0.0)
                bands[b].power += power * overlap / width;
        }
    }

    double total = 0.0;
    for (const auto& band : bands)
        total += band.power;
    for (auto& band : bands)
        band.relativeDb = powerToRelativeDb (band.power, total);
    return bands;
}

SpectrumStats measureSpectrum (std::span<const float* const> channels, std::int64_t numSamples, double sampleRate)
{
    SpectrumStats stats;
    stats.bands = measureBands ({}, 0.0);
    if (!(sampleRate > 0.0) || !std::isfinite (sampleRate))
        return stats;

    const auto order = fftOrderFor (sampleRate);
    const auto fftSize = std::int64_t{1} << order;
    const auto numBins = static_cast<std::size_t> (fftSize / 2 + 1);
    stats.fftSize = static_cast<int> (fftSize);
    stats.binWidthHz = sampleRate / static_cast<double> (fftSize);
    stats.powerSpectrum.assign (numBins, 0.0);
    if (channels.empty() || numSamples <= 0)
        return stats;

    // Frame starts: every hop while a full frame fits, plus one frame aligned to the end of the buffer if the last
    // full frame stops short of it. A buffer shorter than the FFT is one frame with a window of its own length.
    const auto hop = fftSize / 2;
    const auto frameLength = std::min (numSamples, fftSize);
    std::vector<std::int64_t> starts;
    for (std::int64_t start = 0; start + frameLength <= numSamples; start += hop)
        starts.push_back (start);
    if (starts.back() + frameLength < numSamples)
        starts.push_back (numSamples - frameLength);
    stats.frames = static_cast<std::int64_t> (starts.size());

    const auto window = makeHann (frameLength);
    // One-sided power normalised so that the bins sum to the windowed mean square (Parseval: sum |X|^2 over all N
    // bins = N * sum (x w)^2); the window energy turns that into the signal's mean square for stationary input.
    const auto scale = 1.0 / (static_cast<double> (fftSize) * windowEnergy (window));

    const juce::dsp::FFT fft (order);
    std::vector<float> work (static_cast<std::size_t> (2 * fftSize));
    std::size_t channelsUsed = 0;
    for (const auto* channel : channels)
    {
        ++channelsUsed;
        if (channel == nullptr)
            continue; // counts as a silent channel
        for (const auto start : starts)
        {
            std::fill (work.begin(), work.end(), 0.0f);
            for (std::int64_t n = 0; n < frameLength; ++n)
                work[static_cast<std::size_t> (n)] =
                    static_cast<float> (sanitize (channel[start + n]) * window[static_cast<std::size_t> (n)]);
            fft.performRealOnlyForwardTransform (work.data(), true);
            for (std::size_t k = 0; k < numBins; ++k)
            {
                const auto re = static_cast<double> (work[2 * k]);
                const auto im = static_cast<double> (work[2 * k + 1]);
                const auto oneSided = (k == 0 || k == numBins - 1) ? 1.0 : 2.0;
                stats.powerSpectrum[k] += oneSided * (re * re + im * im);
            }
        }
    }

    const auto average = scale / (static_cast<double> (starts.size()) * static_cast<double> (channelsUsed));
    for (auto& p : stats.powerSpectrum)
        p = std::isfinite (p) ? p * average : 0.0;

    stats.bands = measureBands (stats.powerSpectrum, stats.binWidthHz);
    for (const auto& band : stats.bands)
        stats.bandTotalPower += band.power;

    double weightedSum = 0.0;
    for (std::size_t k = 0; k < numBins; ++k)
    {
        stats.totalPower += stats.powerSpectrum[k];
        weightedSum += static_cast<double> (k) * stats.binWidthHz * stats.powerSpectrum[k];
    }
    if (!(stats.totalPower > 0.0))
        return stats;

    stats.centroidHz = weightedSum / stats.totalPower;

    // Rolloff: walk the cumulative power; inside the bin that crosses the target, interpolate over its interval.
    const auto target = rolloffFraction * stats.totalPower;
    double cumulative = 0.0;
    for (std::size_t k = 0; k < numBins; ++k)
    {
        const auto power = stats.powerSpectrum[k];
        if (power > 0.0 && cumulative + power >= target)
        {
            const auto [low, high] = binInterval (k, numBins, stats.binWidthHz);
            stats.rolloffHz = low + std::clamp ((target - cumulative) / power, 0.0, 1.0) * (high - low);
            break;
        }
        cumulative += power;
    }
    return stats;
}

SpectrumStats measureSpectrum (const juce::AudioBuffer<float>& buffer, double sampleRate)
{
    std::vector<const float*> pointers;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        pointers.push_back (buffer.getReadPointer (ch));
    return measureSpectrum (pointers, buffer.getNumSamples(), sampleRate);
}
} // namespace vibe::analysis
