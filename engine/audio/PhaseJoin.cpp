#include "vibe/audio/PhaseJoin.h"

#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <vector>

namespace vibe::audio
{
namespace
{
using Bin = std::complex<float>;

/** Short-time spectra of one length. */
class Spectra
{
public:
    explicit Spectra (int windowSize)
        : size (windowSize)
        , fft (juce::roundToInt (std::log2 (windowSize)))
        , window (static_cast<std::size_t> (windowSize))
    {
        for (int i = 0; i < size; ++i)
            window[static_cast<std::size_t> (i)] = static_cast<float> (
                0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / static_cast<double> (size)));
    }

    [[nodiscard]] int numBins() const noexcept { return size / 2 + 1; }

    /** Of the samples around `centre`; those outside the buffer are 0. */
    [[nodiscard]] std::vector<Bin> at (const juce::AudioBuffer<float>& buffer, int channel, int centre) const
    {
        std::vector<Bin> bins (static_cast<std::size_t> (size));
        auto* const data = reinterpret_cast<float*> (bins.data()); // as std::complex guarantees
        for (int i = std::max (0, size / 2 - centre); i < std::min (size, buffer.getNumSamples() - centre + size / 2);
             ++i)
            data[i] = window[static_cast<std::size_t> (i)] * buffer.getSample (channel, centre - size / 2 + i);
        fft.performRealOnlyForwardTransform (data, true);
        return bins;
    }

    /** Adds the windowed sound of `bins` (which it overwrites) to `sum`, which begins at sample `start`. */
    void addTo (std::vector<float>& sum, int start, std::vector<Bin>& bins, int centre) const
    {
        auto* const data = reinterpret_cast<float*> (bins.data());
        fft.performRealOnlyInverseTransform (data);
        forEach (sum, start, centre, [&] (float& sample, std::size_t i) { sample += window[i] * data[i]; });
    }

    /** Adds the weight that addTo() gives each sample. */
    void addWeight (std::vector<float>& sum, int start, int centre) const
    {
        forEach (sum, start, centre, [&] (float& sample, std::size_t i) { sample += window[i] * window[i]; });
    }

private:
    template <typename Function>
    void forEach (std::vector<float>& sum, int start, int centre, Function&& function) const
    {
        const auto offset = centre - size / 2 - start;
        for (int i = std::max (0, -offset); i < size && i + offset < static_cast<int> (sum.size()); ++i)
            function (sum[static_cast<std::size_t> (i + offset)], static_cast<std::size_t> (i));
    }

    const int size;
    juce::dsp::FFT fft;
    std::vector<float> window;
};

/** For each bin the angle by which `other` is ahead of `signal` at `join.at`, or shortly before it if the window would
    reach beyond the end there: the angle between steady tones is the same everywhere. All bins of a tone get the angle
   of its peak, so that it stays one tone. What is not a steady tone in both (drums, noise) gets 0. */
std::vector<float> anglesBetween (const Spectra& spectra, const juce::AudioBuffer<float>& signal,
                                  const juce::AudioBuffer<float>& other, const PhaseJoin& join)
{
    const auto numBins = static_cast<std::size_t> (spectra.numBins());
    std::vector<float> level (numBins), angles (numBins);
    const auto centre = std::min (join.at, signal.getNumSamples() - join.window / 2);
    // Of `other` against `signal`, there and before it.
    std::vector<Bin> now (numBins), earlier (numBins);
    for (int ch = 0; ch < signal.getNumChannels(); ++ch)
    {
        const auto a = spectra.at (signal, ch, centre), b = spectra.at (other, ch, centre);
        const auto c = spectra.at (signal, ch, centre - join.window / 2),
                   d = spectra.at (other, ch, centre - join.window / 2);
        for (std::size_t i = 0; i < numBins; ++i)
        {
            level[i] += std::norm (a[i]);
            now[i] += b[i] * std::conj (a[i]);
            earlier[i] += d[i] * std::conj (c[i]);
        }
    }

    std::vector<std::size_t> peaks;
    for (std::size_t i = 1; i + 1 < numBins; ++i)
    {
        const auto first = level.begin() + static_cast<std::ptrdiff_t> (i < 2 ? 0 : i - 2);
        const auto last = level.begin() + static_cast<std::ptrdiff_t> (std::min (numBins, i + 3));
        if (level[i] > 0.0f && level[i] >= *std::max_element (first, last))
            peaks.push_back (i);
    }

    // The last frames that turnPhases() turns are cut off where the buffer ends. That spreads each tone over all bins,
    // by 1 / distance: weaker peaks than that belong to the tone, or their part of it would be heard as a click.
    const auto afterJoin = static_cast<float> (signal.getNumSamples() - join.at) / static_cast<float> (join.window);
    if (afterJoin < 0.5f)
    {
        const auto cutAt = 0.5f + 0.5f * std::cos (juce::MathConstants<float>::twoPi * afterJoin); // of the window
        const auto all = peaks;
        const auto isPartOfAnother = [&] (std::size_t peak)
        {
            return std::any_of (
                all.begin(), all.end(),
                [&] (std::size_t other)
                {
                    const auto distance = juce::MathConstants<float>::pi *
                                          std::abs (static_cast<float> (other) - static_cast<float> (peak));
                    return other != peak && level[peak] * distance * distance < level[other] * cutAt * cutAt;
                });
        };
        peaks.erase (std::remove_if (peaks.begin(), peaks.end(), isPartOfAnother), peaks.end());
    }

    constexpr float sameAngle = 0.8f; // cosine
    std::size_t from = 0;
    for (std::size_t p = 0; p < peaks.size(); ++p)
    {
        // A tone reaches to the lowest bin between its peak and the next one.
        const auto peak = peaks[p];
        auto to = numBins;
        if (p + 1 < peaks.size())
            to = static_cast<std::size_t> (
                std::min_element (level.begin() + static_cast<std::ptrdiff_t> (peak),
                                  level.begin() + static_cast<std::ptrdiff_t> (peaks[p + 1])) -
                level.begin());
        const auto around = [peak] (const std::vector<Bin>& bins)
        { return bins[peak - 1] + bins[peak] + bins[peak + 1]; };
        const auto angle = std::arg (around (now));
        if (std::cos (angle - std::arg (around (earlier))) > sameAngle)
            std::fill (angles.begin() + static_cast<std::ptrdiff_t> (from),
                       angles.begin() + static_cast<std::ptrdiff_t> (to), angle);
        from = to;
    }
    return angles;
}

/** Turns the tones of `signal` during `join.turn` samples until they are ahead by `angles`. */
void turnPhases (const Spectra& spectra, juce::AudioBuffer<float>& signal, const std::vector<float>& angles,
                 const PhaseJoin& join)
{
    const auto start = join.at - join.turn - join.window / 2; // nothing is turned before
    const auto count = join.turn + join.window / 2 + (join.fade + 1) / 2;
    const auto hop = join.window / 8;
    // No frame lies after the join: what follows there must not be smeared into the sound before.
    std::vector<int> centres;
    for (auto centre = join.at; centre > start - join.window / 2; centre -= hop)
        centres.push_back (centre);

    std::vector<float> weight (static_cast<std::size_t> (count));
    for (const auto centre : centres)
        spectra.addWeight (weight, start, centre);
    for (int ch = 0; ch < signal.getNumChannels(); ++ch)
    {
        std::vector<float> turned (static_cast<std::size_t> (count));
        for (const auto centre : centres)
        {
            auto bins = spectra.at (signal, ch, centre);
            const auto part =
                std::clamp (1.0f - static_cast<float> (join.at - centre) / static_cast<float> (join.turn), 0.0f, 1.0f);
            for (std::size_t i = 0; i < angles.size(); ++i)
                bins[i] *= std::polar (1.0f, part * angles[i]);
            spectra.addTo (turned, start, bins, centre);
        }
        for (int i = std::max (0, -start); i < count; ++i)
            signal.setSample (ch, start + i,
                              turned[static_cast<std::size_t> (i)] / weight[static_cast<std::size_t> (i)]);
    }
}
} // namespace

void joinInPhase (juce::AudioBuffer<float>& signal, const juce::AudioBuffer<float>& other, const PhaseJoin& join)
{
    if (join.turn > 0)
    {
        const Spectra spectra (join.window);
        turnPhases (spectra, signal, anglesBetween (spectra, signal, other, join), join);
    }

    // The level of the sum depends on how alike the two are: from 1 (the same) to 0 (unrelated).
    const auto start = join.at - join.fade / 2;
    double product = 0.0, energyA = 0.0, energyB = 0.0;
    for (int ch = 0; ch < signal.getNumChannels(); ++ch)
        for (int i = start; i < start + join.fade; ++i)
        {
            const double a = signal.getSample (ch, i), b = other.getSample (ch, i);
            product += a * b;
            energyA += a * a;
            energyB += b * b;
        }
    const auto energy = std::sqrt (energyA * energyB);
    const auto alike = energy > 0.0 ? std::clamp (product / energy, 0.0, 1.0) : 1.0;
    for (int i = 0; i < join.fade; ++i)
    {
        const auto in = static_cast<double> (i + 1) / (join.fade + 1), out = 1.0 - in;
        const auto gain = 1.0 / std::sqrt (in * in + out * out + 2.0 * in * out * alike);
        for (int ch = 0; ch < signal.getNumChannels(); ++ch)
            signal.setSample (ch, start + i,
                              static_cast<float> (gain * (out * signal.getSample (ch, start + i) +
                                                          in * other.getSample (ch, start + i))));
    }
    const auto after = start + join.fade;
    for (int ch = 0; ch < signal.getNumChannels(); ++ch)
        signal.copyFrom (ch, after, other, ch, after, signal.getNumSamples() - after);
}
} // namespace vibe::audio
