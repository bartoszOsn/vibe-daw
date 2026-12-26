#include "vibe/analysis/PitchDetection.h"

#include "vibe/analysis/SpectrogramFft.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <vector>

namespace vibe::analysis
{
namespace
{
constexpr double twoPi = 2.0 * std::numbers::pi;

constexpr std::array<const char*, 12> pitchClassNames{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

double semitoneOf (double frequency)
{
    return 69.0 + 12.0 * std::log2 (frequency / 440.0);
}

bool isCancelled (const std::atomic<bool>* cancel)
{
    return cancel != nullptr && *cancel;
}

std::vector<float> toMono (std::span<const float* const> channels, std::int64_t numSamples)
{
    std::vector<float> mono (static_cast<std::size_t> (std::max<std::int64_t> (0, numSamples)));
    const auto count = std::min<std::size_t> (2, channels.size());
    for (std::size_t i = 0; i < mono.size(); ++i)
    {
        float sum = 0.0f;
        for (std::size_t channel = 0; channel < count; ++channel)
            sum += channels[channel][i];
        mono[i] = std::isfinite (sum) ? sum / static_cast<float> (count) : 0.0f;
    }
    return mono;
}

/** Every second sample, after a half-band low-pass (31 taps, Hamming window). */
std::vector<float> halved (const std::vector<float>& input)
{
    constexpr int halfLength = 15;
    std::array<float, halfLength + 1> taps{}; // of one side; the even ones but the first are 0
    taps[0] = 0.5f;
    for (int i = 1; i <= halfLength; i += 2)
    {
        const auto window = 0.54 + 0.46 * std::cos (std::numbers::pi * i / (halfLength + 1));
        taps[static_cast<std::size_t> (i)] =
            static_cast<float> (window * std::sin (std::numbers::pi * i / 2.0) / (std::numbers::pi * i));
    }
    const auto size = static_cast<std::ptrdiff_t> (input.size());
    const auto at = [&] (std::ptrdiff_t index)
    { return index >= 0 && index < size ? input[static_cast<std::size_t> (index)] : 0.0f; };
    std::vector<float> output (input.size() / 2);
    for (std::size_t i = 0; i < output.size(); ++i)
    {
        const auto centre = static_cast<std::ptrdiff_t> (2 * i);
        auto sum = taps[0] * input[2 * i];
        for (int tap = 1; tap <= halfLength; tap += 2)
            sum += taps[static_cast<std::size_t> (tap)] * (at (centre - tap) + at (centre + tap));
        output[i] = sum;
    }
    return output;
}

//==============================================================================
constexpr double minPitchHz = 30.0;
constexpr double maxPitchHz = 2000.0;
constexpr std::size_t maxPitchFrames = 200;
/** A frame is periodic if the normalised difference to itself one period later is below this (YIN). */
constexpr double periodicBelow = 0.12;
constexpr double samePitchSemitones = 0.35;
constexpr double minPitchShare = 0.5;

/** Power of `frequency` in the frame, relative to the power of a sine that has all of it. */
double shareAt (const float* frame, std::size_t length, double frequency, double sampleRate, double power)
{
    std::complex<double> sum;
    const auto step = std::polar (1.0, -twoPi * frequency / sampleRate);
    std::complex<double> phase{1.0, 0.0};
    for (std::size_t i = 0; i < length; ++i, phase *= step)
        sum += static_cast<double> (frame[i]) * phase;
    return power > 0.0 ? 2.0 * std::norm (sum / static_cast<double> (length)) / power : 0.0;
}

/** The pitch of one frame of `window + maxLag` samples, 0 if it has none. */
double framePitch (const float* frame, std::size_t window, std::size_t maxLag, double sampleRate, double power)
{
    const auto difference = [&] (std::size_t lag)
    {
        double sum = 0.0;
        for (std::size_t i = 0; i < window; ++i)
        {
            const auto d = static_cast<double> (frame[i]) - static_cast<double> (frame[i + lag]);
            sum += d * d;
        }
        return sum;
    };
    std::vector<double> differences (maxLag + 1);
    std::vector<double> normalised (maxLag + 1, 1.0);
    double total = 0.0;
    for (std::size_t lag = 1; lag <= maxLag; ++lag)
    {
        differences[lag] = difference (lag);
        total += differences[lag];
        normalised[lag] = total > 0.0 ? differences[lag] * static_cast<double> (lag) / total : 1.0;
    }

    const auto minLag = static_cast<std::size_t> (sampleRate / maxPitchHz);
    std::size_t period = 0;
    for (auto lag = std::max<std::size_t> (2, minLag); lag < maxLag; ++lag)
        if (normalised[lag] < periodicBelow && normalised[lag] <= normalised[lag + 1])
        {
            period = lag;
            break;
        }
    if (period == 0)
        return 0.0;

    // The minimum between the samples, from a parabola; then again after several periods, which divides its error.
    const auto minimumNear = [&] (std::size_t lag)
    {
        const auto a = differences[lag - 1], b = differences[lag], c = differences[lag + 1];
        const auto curvature = a - 2.0 * b + c;
        return static_cast<double> (lag) + (curvature > 0.0 ? std::clamp (0.5 * (a - c) / curvature, -0.5, 0.5) : 0.0);
    };
    auto exact = minimumNear (period);
    for (double periods = 2.0; periods * exact + 0.25 * exact + 1.0 < static_cast<double> (maxLag); periods *= 2.0)
    {
        const auto reach = std::max (1.0, 0.25 * exact);
        const auto first = static_cast<std::size_t> (std::max (2.0, std::floor (periods * exact - reach)));
        const auto last = std::min (maxLag - 1, static_cast<std::size_t> (std::ceil (periods * exact + reach)));
        const auto best = std::min_element (differences.begin() + static_cast<std::ptrdiff_t> (first),
                                            differences.begin() + static_cast<std::ptrdiff_t> (last + 1));
        exact = minimumNear (static_cast<std::size_t> (best - differences.begin())) / periods;
    }
    const auto frequency = sampleRate / exact;

    // A chord in tune repeats, too, after the period of a note far below it, which nobody hears.
    if (shareAt (frame, window, frequency, sampleRate, power) +
            shareAt (frame, window, 2.0 * frequency, sampleRate, power) <
        0.003)
        return 0.0;
    return frequency;
}

std::optional<PitchEstimate> findPitch (const std::vector<float>& mono, double sampleRate,
                                        const std::atomic<bool>* cancel)
{
    const auto maxLag = static_cast<std::size_t> (sampleRate / minPitchHz);
    const auto window = maxLag * 2;
    const auto frameLength = window + maxLag + 1;
    if (mono.size() < frameLength)
        return std::nullopt;

    struct Frame
    {
        double power = 0.0;
        double semitone = 0.0;
        bool pitched = false;
    };
    const auto room = mono.size() - frameLength;
    const auto count = std::min (maxPitchFrames, room / (window / 2) + 1);
    std::vector<Frame> frames (count);
    double loudest = 0.0;
    const auto startOf = [&] (std::size_t index) { return count > 1 ? room * index / (count - 1) : 0; };
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto* const samples = mono.data() + startOf (i);
        for (std::size_t k = 0; k < window; ++k)
            frames[i].power += static_cast<double> (samples[k]) * static_cast<double> (samples[k]);
        frames[i].power /= static_cast<double> (window);
        loudest = std::max (loudest, frames[i].power);
    }
    if (loudest < 1.0e-9) // -90 dB
        return std::nullopt;

    double total = 0.0;
    std::vector<Frame> pitched;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (isCancelled (cancel))
            return std::nullopt;
        auto& frame = frames[i];
        if (frame.power < loudest * 1.0e-4)
            continue;
        const auto weight = std::sqrt (frame.power); // a long, quiet tail counts, too
        total += weight;
        const auto frequency = framePitch (mono.data() + startOf (i), window, maxLag, sampleRate, frame.power);
        if (frequency > 0.0)
            pitched.push_back ({weight, semitoneOf (frequency), true});
    }
    if (pitched.empty())
        return std::nullopt;

    // The pitch in the middle, by weight, and what is close to it.
    std::sort (pitched.begin(), pitched.end(), [] (const Frame& a, const Frame& b) { return a.semitone < b.semitone; });
    double pitchedTotal = 0.0;
    for (const auto& frame : pitched)
        pitchedTotal += frame.power;
    double sum = 0.0;
    double middle = pitched.back().semitone;
    for (const auto& frame : pitched)
        if ((sum += frame.power) >= pitchedTotal / 2.0)
        {
            middle = frame.semitone;
            break;
        }
    double near = 0.0;
    double mean = 0.0;
    for (const auto& frame : pitched)
        if (std::abs (frame.semitone - middle) <= samePitchSemitones)
        {
            near += frame.power;
            mean += frame.power * frame.semitone;
        }
    const auto share = near / total;
    if (share < minPitchShare)
        return std::nullopt;
    const auto semitone = mean / near;

    PitchEstimate estimate;
    estimate.frequencyHz = 440.0 * std::exp2 ((semitone - 69.0) / 12.0);
    estimate.midiNote = static_cast<int> (std::lround (semitone));
    estimate.cents = (semitone - estimate.midiNote) * 100.0;
    estimate.confidence = std::min (1.0, share);
    return estimate;
}

//==============================================================================
constexpr int keyFftOrder = 13;
constexpr double minKeyHz = 60.0;
constexpr double maxKeyHz = 2000.0;
/** Peaks this far below the strongest of a frame are left out. */
constexpr float minPeakShare = 0.03f; // -30 dB
constexpr double minKeyFit = 0.6;
/** Length of the mean of the peaks' distances from the scale, taken as angles: 1 = all the same, 0 = anywhere. */
constexpr double minTuningAgreement = 0.35;

// Krumhansl and Kessler (1982): how well each pitch class fits a key, from the tonic up.
constexpr std::array<double, 12> majorProfile{6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
constexpr std::array<double, 12> minorProfile{6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};

struct Peak
{
    double semitone = 0.0;
    double frequency = 0.0;
    double strength = 0.0;
};

/** The peaks of one spectrum between minKeyHz and maxKeyHz, their positions found between the bins. */
std::vector<Peak> findPeaks (const std::vector<float>& magnitudes, double binHz)
{
    std::vector<Peak> peaks;
    const auto first = static_cast<std::size_t> (minKeyHz / binHz);
    const auto last = static_cast<std::size_t> (maxKeyHz / binHz);
    const auto strongest = *std::max_element (magnitudes.begin() + static_cast<std::ptrdiff_t> (first),
                                              magnitudes.begin() + static_cast<std::ptrdiff_t> (last));
    if (!(strongest > 0.0f))
        return peaks;
    for (auto bin = first; bin < last; ++bin)
    {
        const auto a = magnitudes[bin - 1], b = magnitudes[bin], c = magnitudes[bin + 1];
        if (b < strongest * minPeakShare || b < a || b <= c)
            continue;
        const auto la = std::log (std::max (a, 1.0e-20f)), lb = std::log (b), lc = std::log (std::max (c, 1.0e-20f));
        const auto curvature = la - 2.0f * lb + lc;
        const auto offset = curvature < 0.0f ? 0.5 * static_cast<double> ((la - lc) / curvature) : 0.0;
        const auto frequency = (static_cast<double> (bin) + offset) * binHz;
        peaks.push_back ({semitoneOf (frequency), frequency, static_cast<double> (b)});
    }
    return peaks;
}

/** Whether a peak is an overtone of a stronger one that is not in tune with the scale (3, 5, 7, ...). */
bool isOddOvertone (const Peak& peak, const std::vector<Peak>& peaks)
{
    return std::any_of (peaks.begin(), peaks.end(),
                        [&peak] (const Peak& lower)
                        {
                            if (lower.strength <= peak.strength || lower.frequency * 2.5 > peak.frequency)
                                return false;
                            const auto number = std::round (peak.frequency / lower.frequency);
                            return number <= 15.0 &&
                                   std::abs (peak.semitone - lower.semitone - 12.0 * std::log2 (number)) < 0.15;
                        });
}

double correlation (const std::array<double, 12>& chroma, const std::array<double, 12>& profile, int tonic)
{
    double meanA = 0.0, meanB = 0.0;
    for (std::size_t i = 0; i < 12; ++i)
    {
        meanA += chroma[i] / 12.0;
        meanB += profile[i] / 12.0;
    }
    double ab = 0.0, aa = 0.0, bb = 0.0;
    for (std::size_t i = 0; i < 12; ++i)
    {
        const auto a = chroma[(i + static_cast<std::size_t> (tonic)) % 12] - meanA;
        const auto b = profile[i] - meanB;
        ab += a * b;
        aa += a * a;
        bb += b * b;
    }
    return aa > 0.0 ? ab / std::sqrt (aa * bb) : 0.0;
}

std::optional<KeyEstimate> findKey (const std::vector<float>& mono, double sampleRate, const std::atomic<bool>* cancel)
{
    SpectrogramFft fft (keyFftOrder);
    const auto size = static_cast<std::size_t> (fft.size());
    const auto hop = size / 2;
    if (mono.size() < size)
        return std::nullopt;

    std::vector<float> window (size);
    for (std::size_t i = 0; i < size; ++i)
        window[i] =
            static_cast<float> (0.5 - 0.5 * std::cos (twoPi * static_cast<double> (i) / static_cast<double> (size)));
    std::vector<float> data (2 * size);
    std::vector<float> magnitudes (size / 2);
    std::vector<std::vector<Peak>> frames;
    std::complex<double> tuning;
    double tuningTotal = 0.0;
    for (std::size_t start = 0; start + size <= mono.size(); start += hop)
    {
        if (isCancelled (cancel))
            return std::nullopt;
        std::fill (data.begin(), data.end(), 0.0f);
        for (std::size_t i = 0; i < size; ++i)
            data[i] = mono[start + i] * window[i];
        fft.performRealOnlyForwardTransform (data.data());
        for (std::size_t bin = 0; bin < magnitudes.size(); ++bin)
            magnitudes[bin] = std::hypot (data[2 * bin], data[2 * bin + 1]);
        auto peaks = findPeaks (magnitudes, sampleRate / static_cast<double> (size));
        for (const auto& peak : peaks)
        {
            if (isOddOvertone (peak, peaks))
                continue;
            tuning += std::polar (peak.strength, twoPi * peak.semitone);
            tuningTotal += peak.strength;
        }
        frames.push_back (std::move (peaks));
    }
    if (!(tuningTotal / static_cast<double> (frames.size()) > 1.0e-5 * static_cast<double> (size)) ||
        std::abs (tuning) < minTuningAgreement * tuningTotal)
        return std::nullopt;
    const auto tuningSemitones = std::arg (tuning) / twoPi;

    std::array<double, 12> chroma{};
    for (const auto& peaks : frames)
        for (const auto& peak : peaks)
        {
            const auto position = peak.semitone - tuningSemitones;
            const auto note = std::round (position);
            // Less for what lies between two notes; the square root, because loud notes are not more in the key.
            const auto weight = std::cos (std::numbers::pi * (position - note)) * std::sqrt (peak.strength);
            chroma[static_cast<std::size_t> ((static_cast<int> (note) % 12 + 12) % 12)] += weight;
        }
    const auto strongest = *std::max_element (chroma.begin(), chroma.end());
    if (std::count_if (chroma.begin(), chroma.end(), [&] (double value) { return value > 0.15 * strongest; }) < 4)
        return std::nullopt;

    struct Candidate
    {
        Key key;
        double fit;
    };
    std::vector<Candidate> candidates;
    for (int tonic = 0; tonic < 12; ++tonic)
    {
        candidates.push_back ({{tonic, false}, correlation (chroma, majorProfile, tonic)});
        candidates.push_back ({{tonic, true}, correlation (chroma, minorProfile, tonic)});
    }
    std::stable_sort (candidates.begin(), candidates.end(),
                      [] (const Candidate& a, const Candidate& b) { return a.fit > b.fit; });
    if (candidates[0].fit < minKeyFit)
        return std::nullopt;

    KeyEstimate estimate;
    estimate.key = candidates[0].key;
    estimate.alternative = candidates[1].key;
    // Half from the fit itself, half from the distance to the next key (0.15 is a clear one).
    const auto fit = std::clamp ((candidates[0].fit - minKeyFit) / 0.3, 0.0, 1.0);
    const auto lead = std::clamp ((candidates[0].fit - candidates[1].fit) / 0.15, 0.0, 1.0);
    estimate.confidence = 0.5 * fit + 0.5 * lead;
    estimate.tuningCents = tuningSemitones * 100.0;
    return estimate;
}
} // namespace

std::string noteName (int midiNote)
{
    const auto pitchClass = (midiNote % 12 + 12) % 12;
    return pitchClassNames[static_cast<std::size_t> (pitchClass)] + std::to_string ((midiNote - pitchClass) / 12 - 1);
}

std::string keyName (const Key& key)
{
    return std::string (pitchClassNames[static_cast<std::size_t> (key.tonic)]) + (key.minor ? " minor" : " major");
}

PitchAnalysis analysePitch (std::span<const float* const> channels, std::int64_t numSamples, double sampleRate,
                            const std::atomic<bool>* cancel)
{
    if (channels.empty() || numSamples <= 0 || !(sampleRate >= 40000.0))
        return {};
    // To about 24 kHz for the pitch, 12 kHz for the key.
    auto signal = toMono (channels, numSamples);
    for (; sampleRate >= 40000.0; sampleRate /= 2.0)
        signal = halved (signal);
    PitchAnalysis result;
    result.pitch = findPitch (signal, sampleRate, cancel);
    if (!result.pitch && !isCancelled (cancel))
        result.key = findKey (halved (signal), sampleRate / 2.0, cancel);
    return result;
}
} // namespace vibe::analysis
