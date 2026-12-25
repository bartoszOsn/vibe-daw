#include "vibe/analysis/TempoDetection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <utility>

namespace vibe::analysis
{
namespace
{
constexpr double windowSeconds = 8.0;
constexpr double windowStepSeconds = 2.0;
constexpr int stepsPerOctave = 96;       ///< of the tempo grid: 0.7 %
constexpr int maxStepsPerWindow = 4;     ///< the tempo may change by 1.5 % per second
constexpr double stepCost = 0.01;        ///< of changing the tempo by one step between two windows
constexpr double usualBpm = 120.0;       ///< of two tempos that fit equally, the closer one to this is taken
constexpr double usualOctaves = 0.7;     ///< width of that preference
constexpr double tightness = 200.0;      ///< cost of a beat distance that does not fit the tempo
constexpr double snapSeconds = 0.02;     ///< a beat belongs to an onset at most this far away
constexpr double weakOnset = 0.1;        ///< relative to the usual beat: less at either end is no beat
constexpr double clearOnsetDb = 1.0;     ///< onsets on the beat below this make the detection less certain
constexpr double noiseDb = 0.3;          ///< onsets of this size may be anything
constexpr std::size_t clearBeats = 4;    ///< fewer beats make the detection less certain
constexpr double clearMargin = 0.16;     ///< a rival tempo closer than this makes the detection less certain
constexpr double roundingSeconds = 0.01; ///< nobody hears a beat move this far

using Curve = std::vector<double>;

double at (const Curve& curve, double index)
{
    if (index < 0.0 || curve.empty() || index > static_cast<double> (curve.size() - 1))
        return 0.0;
    const auto i = static_cast<std::size_t> (index);
    const auto part = index - static_cast<double> (i);
    return part > 0.0 ? curve[i] + part * (curve[i + 1] - curve[i]) : curve[i];
}

/** The onsets that stand out of what is around them, smoothed by a few milliseconds. */
Curve salientOnsets (const std::vector<float>& strength, double framesPerSecond)
{
    const auto count = strength.size();
    std::vector<double> sums (count + 1, 0.0);
    for (std::size_t i = 0; i < count; ++i)
        sums[i + 1] = sums[i] + strength[i];

    const auto reach = static_cast<std::size_t> (0.25 * framesPerSecond);
    Curve sharp (count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto from = i > reach ? i - reach : 0;
        const auto to = std::min (count, i + reach + 1);
        sharp[i] = std::max (0.0, strength[i] - (sums[to] - sums[from]) / static_cast<double> (to - from));
    }
    Curve smooth (count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto before = i > 0 ? sharp[i - 1] : 0.0, after = i + 1 < count ? sharp[i + 1] : 0.0;
        const auto before2 = i > 1 ? sharp[i - 2] : 0.0, after2 = i + 2 < count ? sharp[i + 2] : 0.0;
        smooth[i] = 0.4 * sharp[i] + 0.24 * (before + after) + 0.06 * (before2 + after2);
    }
    return smooth;
}

/** Autocorrelation of `curve` in [from, to) for lags up to maxLag, without the mean: at most 1, and close to 0 if there
    is little but noise. */
Curve autocorrelation (const Curve& curve, std::size_t from, std::size_t to, std::size_t maxLag)
{
    const auto count = to - from;
    const auto mean = std::accumulate (curve.begin() + static_cast<std::ptrdiff_t> (from),
                                       curve.begin() + static_cast<std::ptrdiff_t> (to), 0.0) /
                      static_cast<double> (std::max<std::size_t> (1, count));
    std::vector<float> values (count);
    for (std::size_t i = 0; i < count; ++i)
        values[i] = static_cast<float> (curve[from + i] - mean);

    Curve result (maxLag + 1, 0.0);
    for (std::size_t lag = 0; lag <= maxLag && lag < count; ++lag)
    {
        float sum = 0.0f;
        const auto* a = values.data();
        const auto* b = a + lag;
        for (std::size_t i = 0; i < count - lag; ++i)
            sum += a[i] * b[i];
        // Longer lags have fewer pairs. Half of that is made up for: few pairs also say less.
        const auto share = static_cast<double> (count - lag) / static_cast<double> (count);
        result[lag] = static_cast<double> (sum) / std::sqrt (share);
    }
    const auto energy = result[0] + noiseDb * noiseDb * static_cast<double> (count);
    for (auto& value : result)
        value /= energy;
    return result;
}

std::vector<double> tempoGrid()
{
    std::vector<double> grid;
    const auto count = static_cast<int> (std::floor (std::log2 (maxDetectedBpm / minDetectedBpm) * stepsPerOctave));
    for (int i = 0; i <= count; ++i)
        grid.push_back (minDetectedBpm * std::exp2 (static_cast<double> (i) / stepsPerOctave));
    return grid;
}

/** The frames per beat at the middle of each window. */
struct TempoPath
{
    std::vector<double> framesPerBeat;
    double periodicity = 0.0; ///< mean autocorrelation at the beat, 0..1
    double margin = 0.0;      ///< how much worse the best other tempo fits, half and double aside: 0..1
    double windowStep = 1.0;  ///< frames
    double firstMiddle = 0.0; ///< frame

    [[nodiscard]] double at (double frame) const
    {
        const auto position =
            std::clamp ((frame - firstMiddle) / windowStep, 0.0, static_cast<double> (framesPerBeat.size() - 1));
        return vibe::analysis::at (framesPerBeat, position);
    }
};

TempoPath findTempoPath (const std::array<Curve, 3>& ranges, double framesPerSecond)
{
    const auto grid = tempoGrid();
    const auto length = std::min (ranges[0].size(), static_cast<std::size_t> (windowSeconds * framesPerSecond));
    const auto step = static_cast<std::size_t> (windowStepSeconds * framesPerSecond);
    const auto maxLag = static_cast<std::size_t> (4.0 * 60.0 / minDetectedBpm * framesPerSecond) + 1;

    const auto longestLag = 0.75 * static_cast<double> (length);

    std::vector<Curve> fits;      // by window and tempo
    std::vector<Curve> plainFits; // without the preference for usual tempos
    std::vector<Curve> correlations;
    for (std::size_t from = 0; from + length <= ranges[0].size(); from += step)
    {
        Curve correlation (maxLag + 1, 0.0); // the mean of the ranges: each has its own rhythm
        for (const auto& onsets : ranges)
        {
            const auto one = autocorrelation (onsets, from, from + length, maxLag);
            for (std::size_t lag = 0; lag <= maxLag; ++lag)
                correlation[lag] += one[lag] / static_cast<double> (ranges.size());
        }
        Curve plainFit, fit;
        for (const auto bpm : grid)
        {
            const auto period = 60.0 / bpm * framesPerSecond;
            const auto octaves = std::log2 (bpm / usualBpm) / usualOctaves;
            // The rhythm repeats after a beat, more so after two and most after a bar of four. Only what fits into the
            // window counts.
            const auto beat = std::max (0.0, at (correlation, period));
            double sum = 0.0, weights = 0.0;
            for (const auto& [beats, weight] : {std::pair{1.0, 0.5}, std::pair{2.0, 1.0}, std::pair{4.0, 2.0}})
                if (beats * period < longestLag)
                {
                    sum += weight * at (correlation, beats * period);
                    weights += weight;
                }
            const auto value = weights > 0.0 ? std::sqrt (beat) * sum / weights : 0.0;
            plainFit.push_back (std::max (0.0, value));
            fit.push_back (plainFit.back() * std::exp (-0.5 * octaves * octaves));
        }
        fits.push_back (std::move (fit));
        plainFits.push_back (std::move (plainFit));
        correlations.push_back (correlation);
    }

    // The path with the best sum of fits.
    const auto tempos = static_cast<int> (grid.size());
    Curve best = fits.front();
    std::vector<std::vector<int>> cameFrom;
    for (std::size_t window = 1; window < fits.size(); ++window)
    {
        Curve next (grid.size());
        std::vector<int> from (grid.size());
        for (int tempo = 0; tempo < tempos; ++tempo)
        {
            auto bestBefore = -std::numeric_limits<double>::infinity();
            for (int other = std::max (0, tempo - maxStepsPerWindow);
                 other <= std::min (tempos - 1, tempo + maxStepsPerWindow); ++other)
                if (const auto value = best[static_cast<std::size_t> (other)] - stepCost * std::abs (tempo - other);
                    value > bestBefore)
                {
                    bestBefore = value;
                    from[static_cast<std::size_t> (tempo)] = other;
                }
            next[static_cast<std::size_t> (tempo)] = bestBefore + fits[window][static_cast<std::size_t> (tempo)];
        }
        best = std::move (next);
        cameFrom.push_back (std::move (from));
    }

    TempoPath path;
    std::vector<int> chosen (fits.size());
    path.windowStep = static_cast<double> (step);
    path.firstMiddle = 0.5 * static_cast<double> (length);
    auto tempo = static_cast<int> (std::max_element (best.begin(), best.end()) - best.begin());
    for (auto window = fits.size(); window-- > 0;)
    {
        chosen[window] = tempo;
        path.framesPerBeat.push_back (60.0 / grid[static_cast<std::size_t> (tempo)] * framesPerSecond);
        path.periodicity +=
            std::max (0.0, at (correlations[window], path.framesPerBeat.back())) / static_cast<double> (fits.size());
        if (window > 0)
            tempo = cameFrom[window - 1][static_cast<std::size_t> (tempo)];
    }
    std::reverse (path.framesPerBeat.begin(), path.framesPerBeat.end());

    // The same path at another speed, e.g. 4/3 of it, which is easily mistaken for the beat of a syncopated rhythm.
    const auto fitOfPath = [&] (int steps)
    {
        double sum = 0.0;
        for (std::size_t window = 0; window < fits.size(); ++window)
            if (const auto other = chosen[window] + steps; other >= 0 && other < tempos)
                sum += plainFits[window][static_cast<std::size_t> (other)];
        return sum;
    };
    double rival = 0.0;
    for (int steps = -tempos; steps < tempos; ++steps)
    {
        const auto inOctave = ((steps % stepsPerOctave) + stepsPerOctave) % stepsPerOctave;
        if (std::min (inOctave, stepsPerOctave - inOctave) >= stepsPerOctave / 12) // neither the tempo itself
            rival = std::max (rival, fitOfPath (steps));
    }
    if (const auto fit = fitOfPath (0); fit > 0.0)
        path.margin = std::max (0.0, 1.0 - rival / fit);
    return path;
}

/** The frames of the beats. */
std::vector<double> findBeats (const Curve& onsets, const TempoPath& tempo)
{
    // Strength relative to the onsets around, so quiet parts count as well.
    double meanSquare = 0.0;
    for (const auto value : onsets)
        meanSquare += value * value / static_cast<double> (onsets.size());
    const auto scale = meanSquare > 0.0 ? 1.0 / std::sqrt (meanSquare) : 0.0;

    const auto count = static_cast<int> (onsets.size());
    Curve score (onsets.size());
    std::vector<int> before (onsets.size(), -1);
    for (int frame = 0; frame < count; ++frame)
    {
        const auto period = tempo.at (frame);
        auto best = 0.0; // the first beat
        for (int other = std::max (0, frame - static_cast<int> (period * 1.5));
             other <= frame - static_cast<int> (period * 0.67); ++other)
        {
            const auto off = std::log ((frame - other) / period);
            if (const auto value = score[static_cast<std::size_t> (other)] - tightness * off * off; value > best)
            {
                best = value;
                before[static_cast<std::size_t> (frame)] = other;
            }
        }
        score[static_cast<std::size_t> (frame)] = best + scale * onsets[static_cast<std::size_t> (frame)];
    }

    const auto lastPeriod = static_cast<std::ptrdiff_t> (tempo.at (count));
    const auto searchFrom =
        score.size() > static_cast<std::size_t> (lastPeriod) ? score.end() - lastPeriod : score.begin();
    std::vector<double> beats;
    for (auto frame = static_cast<int> (std::max_element (searchFrom, score.end()) - score.begin()); frame >= 0;
         frame = before[static_cast<std::size_t> (frame)])
        beats.push_back (frame);
    std::reverse (beats.begin(), beats.end());
    return beats;
}

/** Moves `frame` to the highest point of an onset at most `reach` frames away, if there is one, also between two
   frames. Returns the strength of the onset. */
double snapToOnset (const Curve& onsets, double& frame, double reachFrames)
{
    const auto reach = static_cast<std::ptrdiff_t> (std::llround (reachFrames));
    const auto middle = static_cast<std::ptrdiff_t> (std::llround (frame));
    const auto last = static_cast<std::ptrdiff_t> (onsets.size()) - 1;
    const auto from = std::max<std::ptrdiff_t> (0, middle - reach);
    const auto to = std::min (last, middle + reach);
    const auto highest = std::max_element (onsets.begin() + from, onsets.begin() + to + 1) - onsets.begin();
    const auto value = [&onsets, last] (std::ptrdiff_t i)
    { return i >= 0 && i <= last ? onsets[static_cast<std::size_t> (i)] : 0.0; };
    const auto top = value (highest), before = value (highest - 1), after = value (highest + 1);
    if (!(top > 0.0) || before > top || after > top)
        return top; // no onset, or the slope of one further away

    // The top of the parabola through the three points.
    const auto curvature = before - 2.0 * top + after;
    frame = static_cast<double> (highest) + (curvature < 0.0 ? 0.5 * (before - after) / curvature : 0.0);
    frame = std::max (0.0, frame);
    return top;
}
} // namespace

TempoDetection detectTempo (const OnsetEnvelope& envelope)
{
    TempoDetection result;
    if (!(envelope.framesPerSecond > 0.0) || envelope.strength.size() < 2)
        return result;
    const auto onsets = salientOnsets (envelope.strength, envelope.framesPerSecond);
    std::array<Curve, 3> ranges;
    for (std::size_t i = 0; i < ranges.size(); ++i)
        ranges[i] = salientOnsets (envelope.ranges[i], envelope.framesPerSecond);
    const auto path = findTempoPath (ranges, envelope.framesPerSecond);
    auto beats = findBeats (onsets, path);

    // Each beat goes to its onset, and the recording's first and last beats are ones that sound.
    std::vector<double> strengths;
    for (auto& beat : beats)
        strengths.push_back (snapToOnset (onsets, beat, snapSeconds * envelope.framesPerSecond));
    auto sorted = strengths;
    std::sort (sorted.begin(), sorted.end());
    const auto usual = sorted.empty() ? 0.0 : sorted[sorted.size() / 2];
    std::size_t first = 0, end = beats.size();
    while (end > first && strengths[end - 1] <= weakOnset * usual)
        --end;
    while (first < end && strengths[first] <= weakOnset * usual)
        ++first;
    if (end - first < 2)
        return result;

    for (auto i = first; i < end; ++i)
        result.beats.push_back (beats[i] / envelope.framesPerSecond);
    const auto count = result.beats.size();
    result.bpm = 60.0 * static_cast<double> (count - 1) / (result.beats.back() - result.beats.front());
    // Most music has a whole number of beats per minute. It is taken if that moves no beat audibly.
    if (const auto whole = std::round (result.bpm); result.fits (whole, roundingSeconds))
        result.bpm = whole;

    result.slowestBpm = result.fastestBpm = result.bpm;
    for (std::size_t i = 0; i + beatsPerLocalTempo < count; ++i)
    {
        const auto bpm =
            60.0 * static_cast<double> (beatsPerLocalTempo) / (result.beats[i + beatsPerLocalTempo] - result.beats[i]);
        result.slowestBpm = std::min (result.slowestBpm, bpm);
        result.fastestBpm = std::max (result.fastestBpm, bpm);
    }

    result.confidence = std::clamp (path.periodicity, 0.0, 1.0) * std::min (1.0, path.margin / clearMargin) *
                        std::min (1.0, usual / clearOnsetDb) *
                        std::min (1.0, static_cast<double> (count - 1) / static_cast<double> (clearBeats - 1));
    return result;
}
} // namespace vibe::analysis
