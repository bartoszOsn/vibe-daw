#include "vibe/analysis/Transients.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>

namespace vibe::analysis
{
namespace
{
constexpr double stepsPerSecond = 2000.0;
/** An onset counts from this many dB on: the mean rise of all bands, or of those of one range (which has fewer bands,
   so noise makes it vary more). */
constexpr double leastOnsetDb = 1.5;
constexpr double leastOnsetInRangeDb = 4.0;
/** An onset is higher than this many times the mean of the half second around it. */
constexpr double aboveSurroundings = 1.3;
constexpr double surroundingSeconds = 0.25;
/** Two hits are at least this far apart. */
constexpr double leastDistanceSeconds = 0.03;
/** The start of a hit is at most this far before and after the frame in which the sound rises most. */
constexpr double searchBeforeSeconds = 0.02;
constexpr double searchAfterSeconds = 0.012;
/** The level just before a hit (at least a period of a low bass note) and just after its start. */
constexpr double beforeSeconds = 0.02;
constexpr double afterSeconds = 0.01;
/** The end of the recording is a sudden change, too: frames that reach beyond it do not count. */
constexpr double endSeconds = 0.012;
/** The level must rise by this factor somewhere there. */
constexpr double leastJump = 1.5;
/** A hit starts where the level has risen by this share of its jump. */
constexpr double startShare = 0.2;
constexpr double quiet = 1.0e-4; ///< -80 dB; added to levels before they are compared

struct Jump
{
    double ratio = 0.0;
    std::size_t step = 0; ///< where the hit starts
};

float largest (const std::vector<float>& values, std::size_t from, std::size_t to)
{
    from = std::min (from, values.size());
    to = std::min (to, values.size());
    return from < to ? *std::max_element (values.begin() + static_cast<std::ptrdiff_t> (from),
                                          values.begin() + static_cast<std::ptrdiff_t> (to))
                     : 0.0f;
}

/** The clearest jump of `values` with its middle in [from, to). */
Jump findJump (const std::vector<float>& values, std::size_t from, std::size_t to)
{
    const auto before = static_cast<std::size_t> (beforeSeconds * stepsPerSecond);
    const auto after = static_cast<std::size_t> (afterSeconds * stepsPerSecond);
    Jump best;
    for (auto step = from; step < std::min (to, values.size()); ++step)
    {
        const double low = largest (values, step > before ? step - before : 0, step);
        const double high = largest (values, step, step + after);
        const auto ratio = (high + quiet) / (low + quiet);
        if (ratio <= best.ratio * 1.0001)
            continue;
        const auto threshold = low + startShare * (high - low);
        auto start = step;
        while (start + 1 < step + after && start + 1 < values.size() && values[start] < threshold)
            ++start;
        best = {ratio, start};
    }
    return best;
}
} // namespace

TransientFinder::TransientFinder (double rate, int numChannels)
    : sampleRate (rate)
    , stereo (numChannels > 1)
    , stepEnd (std::max<std::int64_t> (1, std::llround (rate / stepsPerSecond)))
{
}

void TransientFinder::finishStep()
{
    level.push_back (stepLevel);
    change.push_back (stepChange);
    stepLevel = stepChange = 0.0f;
    // Counted from the start, so the steps stay exact at rates that are no multiple of theirs.
    stepEnd = std::max<std::int64_t> (
        samples + 1, std::llround (static_cast<double> (level.size() + 1) * sampleRate / stepsPerSecond));
}

void TransientFinder::process (const float* const* channels, int numSamples)
{
    const auto take = [this] (float sample, float& last)
    {
        if (!std::isfinite (sample))
            sample = 0.0f;
        stepLevel = std::max (stepLevel, std::abs (sample));
        stepChange = std::max (stepChange, std::abs (sample - last));
        last = sample;
    };
    for (int i = 0; i < numSamples; ++i)
    {
        take (channels[0][i], lastLeft);
        if (stereo)
            take (channels[1][i], lastRight);
        if (++samples == stepEnd)
            finishStep();
    }
}

std::vector<Transient> TransientFinder::find (const OnsetEnvelope& onsets)
{
    if (samples > 0 && (level.empty() || stepLevel > 0.0f))
        finishStep();

    // How far each frame is above what an onset needs, by all bands or by one range.
    const auto count = onsets.strength.size();
    std::vector<double> onset (count);
    for (std::size_t i = 0; i < count; ++i)
    {
        double inRange = 0.0;
        for (const auto& range : onsets.ranges)
            inRange = std::max (inRange, static_cast<double> (range[i]));
        onset[i] = std::max (onsets.strength[i] / leastOnsetDb, inRange / leastOnsetInRangeDb);
    }
    std::vector<double> sums (count + 1, 0.0);
    std::partial_sum (onset.begin(), onset.end(), sums.begin() + 1);

    const auto reach = static_cast<std::size_t> (surroundingSeconds * onsets.framesPerSecond);
    std::vector<Transient> found;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (onset[i] < 1.0 || (i > 0 && onset[i - 1] > onset[i]) || (i + 1 < count && onset[i + 1] >= onset[i]))
            continue; // not a peak
        const auto from = i > reach ? i - reach : 0, to = std::min (count, i + reach + 1);
        if (onset[i] < aboveSurroundings * (sums[to] - sums[from]) / static_cast<double> (to - from))
            continue;

        const auto time = static_cast<double> (i) / onsets.framesPerSecond;
        if (time > onsets.lengthSeconds - endSeconds)
            break;
        const auto first = static_cast<std::size_t> (std::max (0.0, time - searchBeforeSeconds) * stepsPerSecond);
        const auto last = static_cast<std::size_t> ((time + searchAfterSeconds) * stepsPerSecond);
        const auto inLevel = findJump (level, first, last), inChange = findJump (change, first, last);
        const auto& jump = inChange.ratio > inLevel.ratio ? inChange : inLevel;
        if (jump.ratio < leastJump)
            continue;

        const Transient hit{static_cast<double> (jump.step) / stepsPerSecond, onset[i]};
        if (found.empty() || hit.time - found.back().time >= leastDistanceSeconds)
            found.push_back (hit);
        else if (hit.strength > found.back().strength)
            found.back() = hit;
    }

    double strongest = 0.0;
    for (const auto& hit : found)
        strongest = std::max (strongest, hit.strength);
    for (auto& hit : found)
        hit.strength /= strongest;
    return found;
}
} // namespace vibe::analysis
