// T-061: spectral band analysis (vibe::analysis::measureSpectrum / measureBands).

#include "vibe/analysis/SpectrumStats.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

using Catch::Approx;
using vibe::analysis::levelFloorDb;
using vibe::analysis::measureBands;
using vibe::analysis::measureSpectrum;
using vibe::analysis::spectralBands;
using vibe::analysis::spectrumFftSize;
using vibe::analysis::SpectrumStats;

namespace
{
juce::AudioBuffer<float> sine (double frequency, double seconds, double sampleRate, int channels = 1,
                               double amplitude = 0.5)
{
    const auto length = static_cast<int> (std::llround (seconds * sampleRate));
    juce::AudioBuffer<float> buffer (channels, length);
    for (int n = 0; n < length; ++n)
    {
        const auto value = static_cast<float> (
            amplitude * std::sin (2.0 * std::numbers::pi * frequency * static_cast<double> (n) / sampleRate));
        for (int ch = 0; ch < channels; ++ch)
            buffer.setSample (ch, n, value);
    }
    return buffer;
}

/** Seeded uniform white noise in [-amplitude, amplitude]. Uses the raw mt19937 output (fully specified by the
    standard) instead of std::uniform_real_distribution (implementation-defined), so it is identical on every platform.
 */
juce::AudioBuffer<float> whiteNoise (double seconds, double sampleRate, std::uint32_t seed, int channels = 1,
                                     double amplitude = 0.5)
{
    const auto length = static_cast<int> (std::llround (seconds * sampleRate));
    juce::AudioBuffer<float> buffer (channels, length);
    std::mt19937 rng (seed);
    for (int ch = 0; ch < channels; ++ch)
        for (int n = 0; n < length; ++n)
        {
            const auto unit = static_cast<double> (rng()) / static_cast<double> (std::mt19937::max());
            buffer.setSample (ch, n, static_cast<float> (amplitude * (2.0 * unit - 1.0)));
        }
    return buffer;
}

double bandShare (const SpectrumStats& stats, std::size_t band)
{
    return stats.bands[band].power / stats.bandTotalPower;
}

bool allFinite (const SpectrumStats& stats)
{
    bool ok = std::isfinite (stats.centroidHz) && std::isfinite (stats.rolloffHz) && std::isfinite (stats.totalPower) &&
              std::isfinite (stats.bandTotalPower);
    for (const auto& band : stats.bands)
        ok = ok && std::isfinite (band.power) && std::isfinite (band.relativeDb);
    for (const auto p : stats.powerSpectrum)
        ok = ok && std::isfinite (p);
    return ok;
}

constexpr std::size_t subBand = 0;
constexpr std::size_t bassBand = 1;
constexpr std::size_t midBand = 3;
} // namespace

TEST_CASE ("T-061 AC1 a 100 Hz sine puts at least 99 % of its energy in the bass band")
{
    for (const auto rate : {44100.0, 48000.0, 96000.0})
    {
        CAPTURE (rate);
        const auto stats = measureSpectrum (sine (100.0, 2.0, rate), rate);
        REQUIRE (stats.bands[bassBand].name == "bass");
        CHECK (bandShare (stats, bassBand) >= 0.99);
        // Also relative to the whole spectrum, not only to the 20 Hz-20 kHz total.
        CHECK (stats.bands[bassBand].power / stats.totalPower >= 0.99);
        CHECK (stats.bands[bassBand].relativeDb >= 10.0 * std::log10 (0.99));
    }
}

TEST_CASE ("T-061 AC2 10 s of seeded white noise at 48 kHz gives band energies proportional to bandwidth (+-1 dB)")
{
    const auto stats = measureSpectrum (whiteNoise (10.0, 48000.0, 61u, 2), 48000.0);
    REQUIRE (stats.fftSize == 8192);
    CHECK (stats.binWidthHz == Approx (48000.0 / 8192.0));
    const auto totalWidth = spectralBands.back().highHz - spectralBands.front().lowHz;
    for (std::size_t b = 0; b < spectralBands.size(); ++b)
    {
        const auto expectedDb = 10.0 * std::log10 ((spectralBands[b].highHz - spectralBands[b].lowHz) / totalWidth);
        CAPTURE (spectralBands[b].name, stats.bands[b].relativeDb, expectedDb);
        CHECK (stats.bands[b].relativeDb == Approx (expectedDb).margin (1.0));
    }
    // Including the 40 Hz-wide sub band (about 6.8 bins).
    CHECK (stats.bands[subBand].relativeDb == Approx (10.0 * std::log10 (40.0 / totalWidth)).margin (1.0));
}

TEST_CASE ("T-061 AC3 the spectral centroid of a 1 kHz sine is 1000 +- 20 Hz")
{
    for (const auto rate : {44100.0, 48000.0, 96000.0})
    {
        CAPTURE (rate);
        const auto stats = measureSpectrum (sine (1000.0, 2.0, rate, 2), rate);
        CHECK (stats.centroidHz == Approx (1000.0).margin (20.0));
        CHECK (bandShare (stats, midBand) >= 0.99);
    }
}

TEST_CASE ("T-061 FFT size is 8192 up to 48 kHz and 16384 above")
{
    CHECK (spectrumFftSize (22050.0) == 8192);
    CHECK (spectrumFftSize (44100.0) == 8192);
    CHECK (spectrumFftSize (48000.0) == 8192);
    CHECK (spectrumFftSize (88200.0) == 16384);
    CHECK (spectrumFftSize (96000.0) == 16384);
    CHECK (spectrumFftSize (192000.0) == 16384);

    const auto stats = measureSpectrum (sine (1000.0, 1.0, 96000.0), 96000.0);
    CHECK (stats.fftSize == 16384);
    CHECK (stats.powerSpectrum.size() == 8193u);
    CHECK (stats.binWidthHz == Approx (96000.0 / 16384.0));
}

TEST_CASE ("T-061 white noise at 96 kHz: bands proportional to bandwidth, energy above 20 kHz excluded from the bands")
{
    const auto stats = measureSpectrum (whiteNoise (5.0, 96000.0, 7u), 96000.0);
    const auto totalWidth = spectralBands.back().highHz - spectralBands.front().lowHz;
    for (std::size_t b = 0; b < spectralBands.size(); ++b)
        CHECK (
            stats.bands[b].relativeDb ==
            Approx (10.0 * std::log10 ((spectralBands[b].highHz - spectralBands[b].lowHz) / totalWidth)).margin (1.0));
    // Flat spectrum up to 48 kHz: the 20 Hz-20 kHz bands hold about 19980/48000 of the total.
    CHECK (stats.bandTotalPower / stats.totalPower == Approx (19980.0 / 48000.0).margin (0.02));
}

TEST_CASE ("T-061 power spectrum sums to the mean square of the signal")
{
    // A 0.5 amplitude sine has mean square 0.125; uniform noise in [-0.5, 0.5] has 1/12.
    CHECK (measureSpectrum (sine (440.0, 2.0, 48000.0), 48000.0).totalPower == Approx (0.125).epsilon (0.01));
    CHECK (measureSpectrum (whiteNoise (2.0, 48000.0, 3u), 48000.0).totalPower == Approx (1.0 / 12.0).epsilon (0.02));
}

TEST_CASE ("T-061 white-noise spectral centroid and rolloff are near their theoretical values")
{
    // Flat spectrum from 0 to 24 kHz: centroid 12 kHz, 85 % rolloff 20.4 kHz.
    const auto stats = measureSpectrum (whiteNoise (5.0, 48000.0, 11u), 48000.0);
    CHECK (stats.centroidHz == Approx (12000.0).margin (200.0));
    CHECK (stats.rolloffHz == Approx (0.85 * 24000.0).margin (200.0));
}

TEST_CASE ("T-061 rolloff of a pure sine lies at the sine; rolloff of two tones follows the 85 % rule")
{
    const auto oneTone = measureSpectrum (sine (1000.0, 2.0, 48000.0), 48000.0);
    CHECK (oneTone.rolloffHz == Approx (1000.0).margin (20.0));

    // 1 kHz with 0.9 of the power plus 8 kHz with 0.1: 85 % is reached inside the 1 kHz tone.
    auto mix = sine (1000.0, 2.0, 48000.0, 1, std::sqrt (0.9));
    const auto high = sine (8000.0, 2.0, 48000.0, 1, std::sqrt (0.1));
    mix.addFrom (0, 0, high, 0, 0, mix.getNumSamples());
    CHECK (measureSpectrum (mix, 48000.0).rolloffHz == Approx (1000.0).margin (20.0));

    // 1 kHz with 0.5 and 8 kHz with 0.5: 85 % is reached inside the 8 kHz tone.
    auto even = sine (1000.0, 2.0, 48000.0, 1, std::sqrt (0.5));
    const auto high2 = sine (8000.0, 2.0, 48000.0, 1, std::sqrt (0.5));
    even.addFrom (0, 0, high2, 0, 0, even.getNumSamples());
    const auto evenStats = measureSpectrum (even, 48000.0);
    CHECK (evenStats.rolloffHz == Approx (8000.0).margin (20.0));
    CHECK (evenStats.centroidHz == Approx (4500.0).margin (50.0));
}

TEST_CASE ("T-061 silence gives floor bands and zero centroid and rolloff, never NaN")
{
    juce::AudioBuffer<float> silence (2, 48000);
    silence.clear();
    const auto stats = measureSpectrum (silence, 48000.0);
    CHECK (allFinite (stats));
    CHECK (stats.fftSize == 8192);
    CHECK (stats.powerSpectrum.size() == 4097u);
    CHECK (stats.totalPower == Approx (0.0).margin (0.0));
    CHECK (stats.bandTotalPower == Approx (0.0).margin (0.0));
    CHECK (stats.centroidHz == Approx (0.0).margin (0.0));
    CHECK (stats.rolloffHz == Approx (0.0).margin (0.0));
    for (const auto& band : stats.bands)
    {
        CHECK (band.power == Approx (0.0).margin (0.0));
        CHECK (band.relativeDb == Approx (levelFloorDb).margin (0.0));
    }
}

TEST_CASE ("T-061 empty and invalid input gives a finite empty result")
{
    juce::AudioBuffer<float> empty (2, 0);
    const auto noSamples = measureSpectrum (empty, 48000.0);
    CHECK (allFinite (noSamples));
    CHECK (noSamples.frames == 0);
    CHECK (noSamples.powerSpectrum.size() == 4097u);
    CHECK (noSamples.bands[0].relativeDb == Approx (levelFloorDb).margin (0.0));

    const auto badRate = measureSpectrum (sine (1000.0, 0.1, 48000.0), 0.0);
    CHECK (allFinite (badRate));
    CHECK (badRate.fftSize == 0);
    CHECK (badRate.powerSpectrum.empty());
    CHECK (badRate.bands[bassBand].name == "bass");
    CHECK (badRate.bands[bassBand].relativeDb == Approx (levelFloorDb).margin (0.0));

    CHECK (allFinite (measureSpectrum (sine (1000.0, 0.1, 48000.0), std::numeric_limits<double>::quiet_NaN())));
}

TEST_CASE ("T-061 input shorter than one FFT frame is analysed as one windowed, zero-padded frame")
{
    // 50 ms (2400 samples) of 1 kHz: far shorter than 8192.
    const auto stats = measureSpectrum (sine (1000.0, 0.05, 48000.0), 48000.0);
    CHECK (stats.frames == 1);
    CHECK (allFinite (stats));
    CHECK (stats.centroidHz == Approx (1000.0).margin (20.0));
    CHECK (bandShare (stats, midBand) >= 0.99);
    CHECK (stats.totalPower == Approx (0.125).epsilon (0.05));

    // A single sample is a (white) impulse: finite, energy spread over the whole spectrum.
    juce::AudioBuffer<float> impulse (1, 1);
    impulse.setSample (0, 0, 1.0f);
    const auto one = measureSpectrum (impulse, 48000.0);
    CHECK (allFinite (one));
    CHECK (one.totalPower > 0.0);
    CHECK (one.centroidHz == Approx (12000.0).margin (10.0));
}

TEST_CASE ("T-061 frames cover the whole buffer with 50 % overlap and a final end-aligned frame")
{
    // Exactly one frame.
    CHECK (measureSpectrum (sine (1000.0, 8192.0 / 48000.0, 48000.0), 48000.0).frames == 1);
    // Three full frames at hop 4096 (8192 + 2 * 4096 = 16384 samples).
    CHECK (measureSpectrum (sine (1000.0, 16384.0 / 48000.0, 48000.0), 48000.0).frames == 3);
    // One sample more: a fourth frame aligned to the end.
    CHECK (measureSpectrum (sine (1000.0, 16385.0 / 48000.0, 48000.0), 48000.0).frames == 4);
}

TEST_CASE ("T-061 multichannel power is the average of the channel powers (out-of-phase channels do not cancel)")
{
    auto stereo = sine (1000.0, 1.0, 48000.0, 2);
    const auto mono = measureSpectrum (sine (1000.0, 1.0, 48000.0, 1), 48000.0);
    const auto inPhase = measureSpectrum (stereo, 48000.0);
    stereo.applyGain (1, 0, stereo.getNumSamples(), -1.0f);
    const auto inverted = measureSpectrum (stereo, 48000.0);
    CHECK (inPhase.totalPower == Approx (mono.totalPower).epsilon (1e-6));
    CHECK (inverted.totalPower == Approx (mono.totalPower).epsilon (1e-6));

    // One silent channel halves the power.
    stereo.clear (1, 0, stereo.getNumSamples());
    CHECK (measureSpectrum (stereo, 48000.0).totalPower == Approx (mono.totalPower / 2.0).epsilon (1e-6));
}

TEST_CASE ("T-061 non-finite samples are treated as silence")
{
    auto buffer = sine (1000.0, 1.0, 48000.0);
    buffer.setSample (0, 100, std::numeric_limits<float>::quiet_NaN());
    buffer.setSample (0, 200, std::numeric_limits<float>::infinity());
    const auto stats = measureSpectrum (buffer, 48000.0);
    CHECK (allFinite (stats));
    CHECK (stats.centroidHz == Approx (1000.0).margin (20.0));
}

TEST_CASE ("T-061 fractional bin weighting splits a bin's power by the overlap of its interval with each band")
{
    // Bin width 10 Hz: bin 6 covers [55, 65] Hz, half in sub (20-60), half in bass (60-250).
    std::vector<double> spectrum (2401, 0.0);
    spectrum[6] = 1.0;
    auto bands = measureBands (spectrum, 10.0);
    CHECK (bands[subBand].power == Approx (0.5));
    CHECK (bands[bassBand].power == Approx (0.5));
    CHECK (bands[subBand].relativeDb == Approx (10.0 * std::log10 (0.5)));

    // Bin 2 covers [15, 25] Hz: half below 20 Hz (outside every band), half in sub; sub is then 100 % of the bands.
    std::fill (spectrum.begin(), spectrum.end(), 0.0);
    spectrum[2] = 1.0;
    bands = measureBands (spectrum, 10.0);
    CHECK (bands[subBand].power == Approx (0.5));
    CHECK (bands[subBand].relativeDb == Approx (0.0));
    CHECK (bands[bassBand].relativeDb == Approx (levelFloorDb).margin (0.0));

    // A flat spectrum gives band powers exactly proportional to bandwidth (bin width 5.86 Hz: edges inside bins).
    const auto width = 48000.0 / 8192.0;
    std::vector<double> flat (4097, 1.0);
    bands = measureBands (flat, width);
    for (std::size_t b = 0; b < spectralBands.size(); ++b)
        CHECK (bands[b].power == Approx ((spectralBands[b].highHz - spectralBands[b].lowHz) / width).epsilon (1e-9));
}
