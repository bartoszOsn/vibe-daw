#include "vibe/analysis/LevelStats.h"

#include "vibe/audio/LevelMeter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace vibe::analysis
{
static_assert (levelFloorDb == static_cast<double> (audio::meterFloorDb),
               "analysis and meters share the -inf convention of ADR-059");

namespace
{
/** Loudness offset of ITU-R BS.1770-4: L = -0.691 + 10 log10(sum of weighted mean squares). */
constexpr double loudnessOffset = -0.691;
constexpr double absoluteGateLufs = -70.0;
constexpr double integratedRelativeGateLu = -10.0;
constexpr double rangeRelativeGateLu = -20.0;
/** Gating blocks and sliding windows advance in steps of 100 ms; a momentary block is 4 steps, short-term 30. */
constexpr double stepSeconds = 0.1;
constexpr std::size_t momentarySteps = 4;
constexpr std::size_t shortTermSteps = 30;
/** True-peak interpolation filter: taps per phase and Kaiser window beta. BS.1770-4 Annex 2 uses 12 taps per phase;
    24 with beta 7 keep the half-sample interpolation error within 0.01 dB up to 0.4 fs (12 taps: -0.65 dB at 0.4 fs).
    An abrupt signal start or end still reads a little above the sample peak: the band-limited signal overshoots. */
constexpr int truePeakTapsPerPhase = 24;
constexpr double truePeakKaiserBeta = 7.0;

double toDb (double linear) noexcept
{
    if (!(linear > 0.0) || !std::isfinite (linear))
        return levelFloorDb;
    return std::max (levelFloorDb, 20.0 * std::log10 (linear));
}

double meanSquareToLufs (double meanSquare) noexcept
{
    if (!(meanSquare > 0.0) || !std::isfinite (meanSquare))
        return levelFloorDb;
    return std::max (levelFloorDb, loudnessOffset + 10.0 * std::log10 (meanSquare));
}

/** One biquad section, transposed direct form II, in double precision. */
struct Biquad
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double s1 = 0.0, s2 = 0.0;

    double process (double x) noexcept
    {
        const auto y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }
};

/** The two K-weighting stages of BS.1770-4 (high-shelf "pre-filter" and RLB high-pass), derived for any sample rate
    with the bilinear transform from the analog prototypes behind the 48 kHz coefficients of the recommendation. */
std::array<Biquad, 2> makeKWeighting (double sampleRate) noexcept
{
    std::array<Biquad, 2> stages{};
    {
        constexpr double f0 = 1681.974450955533;
        constexpr double gainDb = 3.999843853973347;
        constexpr double q = 0.7071752369554196;
        const auto k = std::tan (std::numbers::pi * f0 / sampleRate);
        const auto vh = std::pow (10.0, gainDb / 20.0);
        const auto vb = std::pow (vh, 0.4996667741545416);
        const auto a0 = 1.0 + k / q + k * k;
        auto& s = stages[0];
        s.b0 = (vh + vb * k / q + k * k) / a0;
        s.b1 = 2.0 * (k * k - vh) / a0;
        s.b2 = (vh - vb * k / q + k * k) / a0;
        s.a1 = 2.0 * (k * k - 1.0) / a0;
        s.a2 = (1.0 - k / q + k * k) / a0;
    }
    {
        constexpr double f0 = 38.13547087602444;
        constexpr double q = 0.5003270373238773;
        const auto k = std::tan (std::numbers::pi * f0 / sampleRate);
        const auto a0 = 1.0 + k / q + k * k;
        auto& s = stages[1];
        s.b0 = 1.0;
        s.b1 = -2.0;
        s.b2 = 1.0;
        s.a1 = 2.0 * (k * k - 1.0) / a0;
        s.a2 = (1.0 - k / q + k * k) / a0;
    }
    return stages;
}

/** Zeroth-order modified Bessel function of the first kind (power series), for the Kaiser window. */
double besselI0 (double x) noexcept
{
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 50; ++k)
    {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < sum * 1e-17)
            break;
    }
    return sum;
}

/** Polyphase interpolation taps: taps[phase][i] weighs x[m + i - tapsPerPhase/2 + 1] for the value at time
    m + phase / factor. Kaiser-windowed sinc, each phase normalised to unity gain at DC; phase 0 is the identity. */
std::vector<std::array<double, truePeakTapsPerPhase>> makeTruePeakTaps (int factor)
{
    constexpr int half = truePeakTapsPerPhase / 2;
    std::vector<std::array<double, truePeakTapsPerPhase>> taps (static_cast<std::size_t> (factor));
    const auto i0Beta = besselI0 (truePeakKaiserBeta);
    for (int phase = 0; phase < factor; ++phase)
    {
        auto& row = taps[static_cast<std::size_t> (phase)];
        double sum = 0.0;
        for (int i = 0; i < truePeakTapsPerPhase; ++i)
        {
            const auto offset = i - half + 1; // sample offset relative to m
            const auto t = static_cast<double> (phase) / factor - offset;
            const auto sinc = t == 0.0 ? 1.0 : std::sin (std::numbers::pi * t) / (std::numbers::pi * t);
            const auto x = t / half;
            const auto window = besselI0 (truePeakKaiserBeta * std::sqrt (std::max (0.0, 1.0 - x * x))) / i0Beta;
            row[static_cast<std::size_t> (i)] = sinc * window;
            sum += sinc * window;
        }
        for (auto& tap : row)
            tap /= sum;
    }
    return taps;
}

/** Highest absolute value of the interpolated phases 1..factor-1 of `x` (phase 0 is the sample peak) at the output
    positions m + phase/factor for m in [firstPosition, endPosition), with the signal taken as zero outside
    [0, numSamples). */
double interpolatedPeak (const std::vector<float>& x, const std::vector<std::array<double, truePeakTapsPerPhase>>& taps,
                         std::int64_t firstPosition, std::int64_t endPosition)
{
    constexpr std::int64_t half = truePeakTapsPerPhase / 2;
    const auto numSamples = static_cast<std::int64_t> (x.size());
    double peak = 0.0;
    for (std::int64_t m = firstPosition; m < endPosition; ++m)
    {
        const auto first = m - half + 1;
        const bool interior = first >= 0 && first + truePeakTapsPerPhase <= numSamples;
        for (std::size_t phase = 1; phase < taps.size(); ++phase)
        {
            const auto& row = taps[phase];
            double value = 0.0;
            if (interior)
            {
                const float* samples = x.data() + first;
                for (std::size_t i = 0; i < row.size(); ++i)
                    value += row[i] * static_cast<double> (samples[i]);
            }
            else
            {
                for (std::size_t i = 0; i < row.size(); ++i)
                {
                    const auto index = first + static_cast<std::int64_t> (i);
                    if (index >= 0 && index < numSamples)
                        value += row[i] * static_cast<double> (x[static_cast<std::size_t> (index)]);
                }
            }
            peak = std::max (peak, std::abs (value));
        }
    }
    return peak;
}

/** Sum of the step energies [begin, begin + count) as a mean square over count steps of stepLength samples. */
double windowMeanSquare (const std::vector<double>& stepEnergy, std::size_t begin, std::size_t count,
                         std::int64_t stepLength) noexcept
{
    double sum = 0.0;
    for (std::size_t i = begin; i < begin + count; ++i)
        sum += stepEnergy[i];
    return sum / (static_cast<double> (count) * static_cast<double> (stepLength));
}

/** Mean squares of all windows of `count` steps advancing by one step. Empty when there are fewer steps. */
std::vector<double> slidingMeanSquares (const std::vector<double>& stepEnergy, std::size_t count,
                                        std::int64_t stepLength)
{
    std::vector<double> result;
    if (stepEnergy.size() < count)
        return result;
    result.reserve (stepEnergy.size() - count + 1);
    for (std::size_t begin = 0; begin + count <= stepEnergy.size(); ++begin)
        result.push_back (windowMeanSquare (stepEnergy, begin, count, stepLength));
    return result;
}

/** BS.1770-4 integrated loudness from the mean squares of the 400 ms gating blocks. */
double integratedLoudness (const std::vector<double>& blockMeanSquares) noexcept
{
    double sum = 0.0;
    std::size_t count = 0;
    for (const auto ms : blockMeanSquares)
        if (meanSquareToLufs (ms) > absoluteGateLufs)
        {
            sum += ms;
            ++count;
        }
    if (count == 0)
        return levelFloorDb;

    const auto relativeGate = meanSquareToLufs (sum / static_cast<double> (count)) + integratedRelativeGateLu;
    sum = 0.0;
    count = 0;
    for (const auto ms : blockMeanSquares)
        if (const auto loudness = meanSquareToLufs (ms); loudness > absoluteGateLufs && loudness > relativeGate)
        {
            sum += ms;
            ++count;
        }
    return count == 0 ? levelFloorDb : meanSquareToLufs (sum / static_cast<double> (count));
}

/** EBU Tech 3342 loudness range from the short-term mean squares. */
double loudnessRange (const std::vector<double>& shortTermMeanSquares)
{
    double sum = 0.0;
    std::size_t count = 0;
    for (const auto ms : shortTermMeanSquares)
        if (meanSquareToLufs (ms) > absoluteGateLufs)
        {
            sum += ms;
            ++count;
        }
    if (count == 0)
        return 0.0;

    const auto relativeGate = meanSquareToLufs (sum / static_cast<double> (count)) + rangeRelativeGateLu;
    std::vector<double> gated;
    for (const auto ms : shortTermMeanSquares)
        if (const auto loudness = meanSquareToLufs (ms); loudness > absoluteGateLufs && loudness > relativeGate)
            gated.push_back (loudness);
    if (gated.empty())
        return 0.0;

    std::sort (gated.begin(), gated.end());
    const auto percentile = [&gated] (double p)
    {
        const auto index = static_cast<std::size_t> (std::lround (p * static_cast<double> (gated.size() - 1)));
        return gated[index];
    };
    return std::max (0.0, percentile (0.95) - percentile (0.10));
}

double maxLoudness (const std::vector<double>& meanSquares) noexcept
{
    double result = levelFloorDb;
    for (const auto ms : meanSquares)
        result = std::max (result, meanSquareToLufs (ms));
    return result;
}
} // namespace

int truePeakOversampling (double sampleRate) noexcept
{
    if (!(sampleRate > 0.0))
        return 4;
    const auto needed = static_cast<int> (std::ceil (176400.0 / sampleRate - 1e-9));
    return std::clamp (needed, 4, 16);
}

LevelStats measureLevels (std::span<const float* const> channels, std::int64_t numSamples, double sampleRate)
{
    LevelStats stats;
    if (channels.empty() || numSamples <= 0 || !(sampleRate > 0.0) || !std::isfinite (sampleRate))
        return stats;

    const auto stepLength = std::max<std::int64_t> (1, std::llround (sampleRate * stepSeconds));
    const auto numSteps = static_cast<std::size_t> (numSamples / stepLength);
    std::vector<double> stepEnergy (numSteps, 0.0); // K-weighted squares summed over channels (weights 1.0)
    const auto truePeakTaps = makeTruePeakTaps (truePeakOversampling (sampleRate));

    double totalSquares = 0.0;
    double overallPeak = 0.0;
    double overallTruePeak = 0.0;
    std::vector<float> clean (static_cast<std::size_t> (numSamples));

    for (const auto* source : channels)
    {
        // Copy with non-finite samples replaced by 0 (and counted as clipped); a missing channel reads as silence.
        double peak = 0.0;
        double squares = 0.0;
        for (std::int64_t i = 0; i < numSamples; ++i)
        {
            auto value = source != nullptr ? source[i] : 0.0f;
            if (!std::isfinite (value))
            {
                ++stats.clippedSamples;
                value = 0.0f;
            }
            else if (std::abs (value) >= clipLevel)
            {
                ++stats.clippedSamples;
            }
            clean[static_cast<std::size_t> (i)] = value;
            peak = std::max (peak, static_cast<double> (std::abs (value)));
            squares += static_cast<double> (value) * static_cast<double> (value);
        }

        auto kWeighting = makeKWeighting (sampleRate);
        for (std::size_t step = 0; step < numSteps; ++step)
        {
            double energy = 0.0;
            const auto begin = static_cast<std::int64_t> (step) * stepLength;
            for (std::int64_t i = begin; i < begin + stepLength; ++i)
            {
                const auto y = kWeighting[1].process (kWeighting[0].process (clean[static_cast<std::size_t> (i)]));
                energy += y * y;
            }
            stepEnergy[step] += energy;
        }

        // Output positions m in [-half, numSamples + half) cover the filter tails at both ends.
        constexpr std::int64_t half = truePeakTapsPerPhase / 2;
        const auto truePeak = std::max (peak, interpolatedPeak (clean, truePeakTaps, -half, numSamples + half));

        ChannelLevels levels;
        levels.samplePeakDb = toDb (peak);
        levels.truePeakDb = toDb (truePeak);
        levels.rmsDb = toDb (std::sqrt (squares / static_cast<double> (numSamples)));
        stats.channels.push_back (levels);

        totalSquares += squares;
        overallPeak = std::max (overallPeak, peak);
        overallTruePeak = std::max (overallTruePeak, truePeak);
    }

    stats.samplePeakDb = toDb (overallPeak);
    stats.truePeakDb = toDb (overallTruePeak);
    const auto overallRms = std::sqrt (totalSquares / (static_cast<double> (numSamples) * channels.size()));
    stats.crestFactorDb =
        overallPeak > 0.0 && overallRms > 0.0 ? std::max (0.0, toDb (overallPeak) - toDb (overallRms)) : 0.0;

    const auto momentary = slidingMeanSquares (stepEnergy, momentarySteps, stepLength);
    const auto shortTerm = slidingMeanSquares (stepEnergy, shortTermSteps, stepLength);
    stats.integratedLufs = integratedLoudness (momentary);
    stats.maxMomentaryLufs = maxLoudness (momentary);
    stats.maxShortTermLufs = maxLoudness (shortTerm);
    stats.loudnessRangeLu = loudnessRange (shortTerm);

    if (channels.size() < 2)
    {
        stats.correlation = 1.0;
    }
    else
    {
        double sumLR = 0.0, sumLL = 0.0, sumRR = 0.0;
        const auto* left = channels[0];
        const auto* right = channels[1];
        for (std::int64_t i = 0; left != nullptr && right != nullptr && i < numSamples; ++i)
        {
            const auto l = std::isfinite (left[i]) ? static_cast<double> (left[i]) : 0.0;
            const auto r = std::isfinite (right[i]) ? static_cast<double> (right[i]) : 0.0;
            sumLR += l * r;
            sumLL += l * l;
            sumRR += r * r;
        }
        const auto denominator = std::sqrt (sumLL * sumRR);
        stats.correlation =
            denominator > 0.0 && std::isfinite (denominator) ? std::clamp (sumLR / denominator, -1.0, 1.0) : 0.0;
    }
    return stats;
}

LevelStats measureLevels (const juce::AudioBuffer<float>& buffer, double sampleRate)
{
    std::vector<const float*> pointers;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        pointers.push_back (buffer.getReadPointer (ch));
    return measureLevels (pointers, buffer.getNumSamples(), sampleRate);
}

LevelStats measureLevels (const juce::AudioBuffer<float>& buffer, double sampleRate, std::int64_t begin,
                          std::int64_t count)
{
    const auto numSamples = static_cast<std::int64_t> (buffer.getNumSamples());
    if (begin < 0 || count <= 0 || begin > numSamples - count)
        return {};

    std::vector<const float*> pointers;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        pointers.push_back (buffer.getReadPointer (ch) + begin);
    auto stats = measureLevels (pointers, count, sampleRate);
    if (stats.channels.empty())
        return stats;

    // True peak again, with the samples around the span as the interpolation filter's input instead of silence and
    // only the inter-sample positions inside the span (between its first sample and the span's end) measured.
    const auto truePeakTaps = makeTruePeakTaps (truePeakOversampling (sampleRate));
    std::vector<float> clean (static_cast<std::size_t> (numSamples));
    double overallTruePeak = 0.0;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        const auto* source = buffer.getReadPointer (ch);
        double peak = 0.0;
        for (std::int64_t i = 0; i < numSamples; ++i)
        {
            const auto value = std::isfinite (source[i]) ? source[i] : 0.0f;
            clean[static_cast<std::size_t> (i)] = value;
            if (i >= begin && i < begin + count)
                peak = std::max (peak, static_cast<double> (std::abs (value)));
        }
        const auto truePeak = std::max (peak, interpolatedPeak (clean, truePeakTaps, begin, begin + count));
        auto& levels = stats.channels[static_cast<std::size_t> (ch)];
        levels.truePeakDb = toDb (truePeak);
        overallTruePeak = std::max (overallTruePeak, truePeak);
    }
    stats.truePeakDb = toDb (overallTruePeak);
    return stats;
}
} // namespace vibe::analysis
