#include "vibe/analysis/LiveSpectrum.h"

#include "vibe/analysis/SpectrumStats.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace vibe::analysis
{
namespace
{
/** Position (in bins, may be fractional) to frequency. */
double frequencyAt (double position) noexcept
{
    return LiveSpectrum::lowestHz * std::pow (LiveSpectrum::highestHz / LiveSpectrum::lowestHz,
                                              position / static_cast<double> (LiveSpectrum::numBins - 1));
}

double decibels (double power) noexcept
{
    return power > 0.0 ? std::max (LiveSpectrum::floorDb, 10.0 * std::log10 (power)) : LiveSpectrum::floorDb;
}

float finite (float sample) noexcept
{
    return std::isfinite (sample) ? sample : 0.0f;
}
} // namespace

std::vector<double> LiveSpectrum::frequencies()
{
    std::vector<double> result;
    result.reserve (static_cast<std::size_t> (numBins));
    for (int i = 0; i < numBins; ++i)
        result.push_back (std::round (frequencyAt (i) * 100.0) / 100.0);
    return result;
}

std::vector<double> LiveSpectrum::bandsOf (const std::vector<double>& spectrum)
{
    static_assert (numBins % binsPerBand == 0);
    std::vector<double> bands;
    for (auto first = spectrum.begin(); first != spectrum.end(); first += binsPerBand)
        bands.push_back (*std::max_element (first, first + binsPerBand));
    return bands;
}

std::vector<double> LiveSpectrum::bandFrequencies()
{
    std::vector<double> result;
    for (int first = 0; first < numBins; first += binsPerBand)
        result.push_back (std::round (frequencyAt (first + 0.5 * (binsPerBand - 1)) * 10.0) / 10.0);
    return result;
}

LiveSpectrum::LiveSpectrum (double sampleRate)
    : rate (sampleRate)
    , fft (std::countr_zero (static_cast<unsigned int> (spectrumFftSize (sampleRate))))
{
    const auto size = static_cast<std::size_t> (fft.size());
    window.resize (size);
    for (std::size_t n = 0; n < size; ++n)
    {
        const auto s = std::sin (std::numbers::pi * (static_cast<double> (n) + 0.5) / static_cast<double> (size));
        window[n] = static_cast<float> (s * s);
    }
    data.resize (2 * size);
    power.resize (size / 2 + 1);

    const auto lastFftBin = power.size() - 1;
    const auto fftBinHz = rate / static_cast<double> (size);
    for (int i = 0; i < numBins; ++i)
    {
        Bin bin;
        const auto centre = frequencyAt (i) / fftBinHz;
        bin.audible = centre < static_cast<double> (lastFftBin - 1);
        if (bin.audible)
        {
            bin.below = std::max (std::size_t{1}, static_cast<std::size_t> (centre));
            bin.offset = centre - static_cast<double> (bin.below);
            const auto edge = [&] (double position)
            { return std::min (static_cast<std::size_t> (std::ceil (frequencyAt (position) / fftBinHz)), lastFftBin); };
            bin.first = edge (i - 0.5);
            bin.last = edge (i + 0.5);
        }
        bins.push_back (bin);
    }
}

std::vector<double> LiveSpectrum::measure (std::span<const float> left, std::span<const float> right)
{
    const auto size = static_cast<std::size_t> (fft.size());
    std::vector<double> levels (static_cast<std::size_t> (numBins), floorDb);
    if (left.size() < size || right.size() < size)
        return levels;

    // Raw pointers: a debug build does not inline the operators of vector and span, and analysis.masking measures
    // tens of thousands of spectra (T-150).
    const auto* const leftIn = left.data();
    const auto* const rightIn = right.data();
    const auto* const shape = window.data();
    auto* const complex = data.data();
    bool silent = true;
    for (std::size_t n = 0; n < size; ++n)
    {
        const auto l = finite (leftIn[n]);
        const auto r = finite (rightIn[n]);
        silent = silent && l <= 0.0f && l >= 0.0f && r <= 0.0f && r >= 0.0f;
        complex[2 * n] = l * shape[n];
        complex[2 * n + 1] = r * shape[n];
    }
    if (silent)
        return levels;

    // Both channels in one complex transform: with Z = L + iR, |Z[k]|^2 + |Z[N - k]|^2 = 2 (|L[k]|^2 + |R[k]|^2).
    fft.performForwardTransform (data.data());
    // The peak of a sine of amplitude 1 is N/4 with a Hann window (half the amplitude, half the window's sum).
    const auto scale = 4.0 / static_cast<double> (size);
    const auto squared = [&] (std::size_t k)
    {
        const auto re = static_cast<double> (complex[2 * k]);
        const auto im = static_cast<double> (complex[2 * k + 1]);
        return re * re + im * im;
    };
    auto* const powers = power.data();
    for (std::size_t k = 0, count = power.size(); k < count; ++k)
        powers[k] = 0.25 * scale * scale * (squared (k) + squared ((size - k) % size));

    for (std::size_t i = 0; i < bins.size(); ++i)
    {
        const auto& bin = bins[i];
        if (!bin.audible)
            continue;
        if (bin.first == bin.last)
        {
            // The parabola around the stronger neighbour: neighbouring parabolas meet at the FFT bins, so none of them
            // rises above the peak from the side.
            const bool upper = power[bin.below + 1] > power[bin.below];
            const auto middle = upper ? bin.below + 1 : bin.below;
            const auto offset = upper ? bin.offset - 1.0 : bin.offset;
            const auto before = decibels (power[middle - 1]);
            const auto at = decibels (power[middle]);
            const auto after = decibels (power[middle + 1]);
            levels[i] = std::max (floorDb, at + 0.5 * offset * (after - before) +
                                               0.5 * offset * offset * (after - 2.0 * at + before));
            continue;
        }
        levels[i] = decibels (*std::max_element (power.begin() + static_cast<std::ptrdiff_t> (bin.first),
                                                 power.begin() + static_cast<std::ptrdiff_t> (bin.last)));
    }
    return levels;
}
} // namespace vibe::analysis
