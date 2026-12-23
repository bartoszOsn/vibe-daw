#pragma once

#include "vibe/analysis/LevelStats.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace vibe::analysis
{
/**
    Average spectrum and spectral band analysis of an audio buffer (T-061, part of the analysis "ears").

    A pure, offline DSP function like measureLevels(): it reads the samples, allocates its own scratch memory and keeps
    no state, so it may run on any thread except the audio thread.

    Method (Welch average):
    - FFT size spectrumFftSize(sampleRate): 8192 up to 48 kHz, 16384 above. Bin k sits at k * binWidthHz.
    - Hann window w[n] = sin^2(pi (n + 0.5) / N) (sums to 1 at 50 % overlap), frames advance by N/2. When the last full
      frame does not end at the end of the buffer, one more frame is aligned to the end, so every sample is analysed
      and no frame is zero-padded (no truncation splatter).
    - A buffer shorter than N is one frame: a Hann window of the buffer's own length, zero-padded to N.
    - Power per bin is one-sided and normalised by the window energy, so the spectrum sums to the mean square of the
      signal (a full-scale sine sums to 0.5). Power is averaged over frames and over channels (average channel power,
      not a mono sum: out-of-phase channels do not cancel).
    - Non-finite input samples (NaN, +-inf) are treated as 0.

    Bands: each bin covers the frequency interval [f - binWidthHz/2, f + binWidthHz/2] (clamped to [0, Nyquist]); its
    power is split between bands in proportion to the overlap of that interval with each band (fractional bin
    weighting). Band "relativeDb" is relative to the sum of the seven bands (the energy between 20 Hz and 20 kHz), so
    the seven bands always add up to 100 % and energy outside 20 Hz-20 kHz (DC, rumble, ultrasonics) does not lower
    them. Bands above Nyquist (sample rates below 40 kHz) simply receive less or no power.

    Silence (or no input): every band power is 0 and relativeDb is levelFloorDb (-160, ADR-059); centroid and rolloff
   are 0. No result is ever NaN or infinite.
*/

/** One analysis band: name (camelCase, used in JSON later) and edges in Hz. */
struct SpectralBand
{
    std::string_view name;
    double lowHz;
    double highHz;
};

/** The seven analysis bands, low to high; together they cover 20 Hz-20 kHz without gaps. */
inline constexpr std::array<SpectralBand, 7> spectralBands{{
    {"sub", 20.0, 60.0},
    {"bass", 60.0, 250.0},
    {"lowMid", 250.0, 500.0},
    {"mid", 500.0, 2000.0},
    {"upperMid", 2000.0, 4000.0},
    {"presence", 4000.0, 6000.0},
    {"air", 6000.0, 20000.0},
}};

/** Spectral rolloff is the frequency below which this fraction of the total spectrum power lies. */
inline constexpr double rolloffFraction = 0.85;

/** Energy of one band. */
struct BandEnergy
{
    std::string_view name;
    double lowHz = 0.0;
    double highHz = 0.0;
    double power = 0.0;               ///< Mean-square power in the band (same units as the spectrum).
    double relativeDb = levelFloorDb; ///< 10 log10(power / bandTotalPower), floored at levelFloorDb.
};

/** Result of measureSpectrum(). */
struct SpectrumStats
{
    int fftSize = 0;         ///< FFT length N (0 when sampleRate is invalid).
    double binWidthHz = 0.0; ///< sampleRate / N.
    std::int64_t frames = 0; ///< Number of FFT frames averaged per channel.

    /** Average one-sided power spectrum, N/2 + 1 bins from 0 Hz to Nyquist; sums to the signal's mean square. Empty
        when sampleRate is invalid; all zero for silence. */
    std::vector<double> powerSpectrum;

    /** The seven bands of spectralBands, in that order. */
    std::array<BandEnergy, spectralBands.size()> bands{};

    double bandTotalPower = 0.0; ///< Sum of the band powers (power between 20 Hz and 20 kHz).
    double totalPower = 0.0;     ///< Sum of the whole spectrum (0 Hz to Nyquist) = mean square of the signal.

    /** Power-weighted mean frequency of the whole spectrum, sum(f P) / sum(P), Hz. 0 for silence. */
    double centroidHz = 0.0;

    /** Frequency below which rolloffFraction of the whole spectrum's power lies, Hz, interpolated within a bin's
        interval (each bin's power spread evenly over it). 0 for silence. */
    double rolloffHz = 0.0;
};

/** FFT size used at `sampleRate`: 8192 up to 48 kHz, 16384 above. */
[[nodiscard]] int spectrumFftSize (double sampleRate) noexcept;

/** Splits a one-sided power spectrum (bin k at k * binWidthHz) into the seven bands with fractional bin weighting and
    fills their power and relativeDb. Exposed for tests and for later consumers of a stored spectrum. */
[[nodiscard]] std::array<BandEnergy, spectralBands.size()> measureBands (std::span<const double> powerSpectrum,
                                                                         double binWidthHz);

/** Analyses `numSamples` samples of each channel (each pointer must have numSamples samples). Returns an empty result
    (fftSize 0, no spectrum, floor bands) when sampleRate <= 0 or is not finite; a zero spectrum when there are no
    channels or no samples. */
[[nodiscard]] SpectrumStats measureSpectrum (std::span<const float* const> channels, std::int64_t numSamples,
                                             double sampleRate);

/** measureSpectrum() over every channel of `buffer`. */
[[nodiscard]] SpectrumStats measureSpectrum (const juce::AudioBuffer<float>& buffer, double sampleRate);
} // namespace vibe::analysis
