#pragma once

#include "vibe/analysis/SpectrogramFft.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vibe::analysis
{
/**
    How suddenly a recording gets louder, over time (T-133): the input of tempo detection (TempoDetection.h).

    Method: a Hann-windowed FFT of about 21 ms every 5 ms, the energy summed over the first two channels (so a signal
    that is out of phase between them does not cancel) in bands of a third of an octave, in dB above a floor that
    follows the loudest sound so far. The strength of a frame is the mean over the bands of their rise in dB within
    10 ms. Frames 40 dB below the loudest one of the recording have the strength 0, so the noise at the start of a
    recording is no onset. A drum hit rises by many dB in many bands; a pad, or steady noise, hardly rises.
*/
struct OnsetEnvelope
{
    double framesPerSecond = 0.0;
    /** One value per frame, >= 0, in dB. Frame i is about the time i / framesPerSecond of the file. */
    std::vector<float> strength;
    /** The same for the bands below 200 Hz, up to 2 kHz and above: what a bass drum, a snare and a hi-hat do. */
    std::array<std::vector<float>, 3> ranges;
    double lengthSeconds = 0.0; ///< of the recording
};

/** Makes the OnsetEnvelope of a recording that is given in blocks, so memory use hardly depends on its length. Any
    thread but the audio thread: it allocates. */
class OnsetAnalyser final
{
public:
    /** `sampleRate` > 0, `numChannels` >= 1 (only the first two are used). */
    OnsetAnalyser (double sampleRate, int numChannels);

    /** The next samples: `numChannels` pointers to `numSamples` samples each. NaN and infinity count as silence. */
    void process (const float* const* channels, int numSamples);

    /** The envelope of everything given so far. Call once, at the end. */
    [[nodiscard]] OnsetEnvelope finish();

private:
    struct Band
    {
        int firstBin = 0, lastBin = 0; ///< inclusive
        std::size_t range = 0;         ///< index of OnsetEnvelope::ranges
    };

    void push (float left, float right);
    void analyseFrame();

    const double sampleRate;
    const bool stereo;
    const int hop;
    SpectrogramFft fft;
    std::vector<float> window;
    std::vector<Band> bands;
    std::array<int, 3> bandsInRange{};
    std::vector<float> input; ///< ring buffer of the last fft.size() samples, interleaved left and right
    std::size_t writePosition = 0;
    int untilNextFrame = 0;
    std::int64_t samples = 0;
    std::vector<float> spectrum;               ///< scratch
    std::vector<std::vector<double>> previous; ///< band energies of the last frames, the oldest first
    std::vector<double> energies;              ///< scratch
    double loudest = 0.0;                      ///< band energy, decaying
    double loudestEver = 0.0;
    std::vector<float> loudestInFrame; ///< band energy
    OnsetEnvelope envelope;
};
} // namespace vibe::analysis
