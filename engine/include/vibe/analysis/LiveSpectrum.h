#pragma once

#include "vibe/analysis/SpectrogramFft.h"

#include <span>
#include <vector>

namespace vibe::analysis
{
/**
    The spectrum of the most recent samples of a stereo signal for the live graphs (T-127): 240 bins, evenly spaced on a
    logarithmic axis from 20 Hz to 20 kHz (24 per octave), in dB.

    One Hann-windowed FFT of spectrumFftSize (sampleRate) samples (0.17 s at 48 kHz, the size of the spectral band
    analysis). Left and right are averaged by power, so signals in opposite phase do not cancel. A sine reads its peak
    level, 0 dB for full scale on both channels, within +0.4 and -1.4 dB (less if it lies between two FFT bins).

    A bin that covers FFT bins shows the strongest one. The others (below about 200 Hz the FFT bins are further apart
    than ours) lie on parabolas through the levels of the FFT bins, so the peak of a low tone (from 25 Hz) is within one
    of our bins of its frequency, too.

    Not thread-safe: owns its scratch memory.
*/
class LiveSpectrum final
{
public:
    static constexpr int numBins = 240;
    static constexpr double lowestHz = 20.0;
    static constexpr double highestHz = 20000.0;
    static constexpr double floorDb = -160.0;

    /** The centre frequency of every bin. */
    [[nodiscard]] static std::vector<double> frequencies();

    /** A third of an octave: this many of our bins. */
    static constexpr int binsPerBand = 8;
    /** The spectrum in 30 third-octave bands (live.getData): the strongest bin of each. */
    [[nodiscard]] static std::vector<double> bandsOf (const std::vector<double>& spectrum);
    /** The centre frequency of each of these bands. */
    [[nodiscard]] static std::vector<double> bandFrequencies();

    explicit LiveSpectrum (double sampleRate);

    [[nodiscard]] double sampleRate() const noexcept { return rate; }
    /** The number of samples measure() needs per channel. */
    [[nodiscard]] int fftSize() const noexcept { return fft.size(); }

    /** The spectrum of fftSize() samples per channel: numBins values in dB, at least floorDb. NaN and infinite samples
        count as 0. */
    [[nodiscard]] std::vector<double> measure (std::span<const float> left, std::span<const float> right);

private:
    /** Which FFT bins make up one of our bins. */
    struct Bin
    {
        std::size_t below = 0; ///< FFT bin at or below the centre frequency (at least 1)
        double offset = 0.0;   ///< position of the centre from there, in FFT bins
        std::size_t first = 0; ///< FFT bins inside our bin: [first, last)
        std::size_t last = 0;
        bool audible = false; ///< below the Nyquist frequency
    };

    double rate;
    SpectrogramFft fft;
    std::vector<float> window;
    std::vector<float> data;   ///< interleaved complex numbers
    std::vector<double> power; ///< of each FFT bin, a full-scale sine = 1
    std::vector<Bin> bins;
};
} // namespace vibe::analysis
