#pragma once

#include "vibe/analysis/OnsetEnvelope.h"

#include <cstdint>
#include <vector>

namespace vibe::analysis
{
/** The start of a hit or note in a recording. */
struct Transient
{
    double time = 0.0;     ///< seconds from the start of the recording
    double strength = 0.0; ///< how suddenly it starts, relative to the clearest one of the recording: 0..1
};

/**
    Finds the hits of a recording (T-134, docs/decisions/T-134.md). The OnsetEnvelope says where the sound rises
   suddenly in some range of frequencies, to about 10 ms. The exact place is where the level jumps, in half
   milliseconds: of the signal, or of its change from sample to sample, in which a hi-hat stands out of a ringing drum.

    Is given the same blocks as the OnsetAnalyser. Any thread but the audio thread: it allocates.
*/
class TransientFinder final
{
public:
    /** `sampleRate` > 0, `numChannels` >= 1 (only the first two are used). */
    TransientFinder (double sampleRate, int numChannels);

    void process (const float* const* channels, int numSamples);

    /** The hits of everything given so far, in order. `onsets` is the envelope of the same recording. */
    [[nodiscard]] std::vector<Transient> find (const OnsetEnvelope& onsets);

private:
    void finishStep();

    const double sampleRate;
    const bool stereo;
    std::vector<float> level;  ///< largest sample of each step
    std::vector<float> change; ///< largest difference between two samples of each step
    float stepLevel = 0.0f, stepChange = 0.0f, lastLeft = 0.0f, lastRight = 0.0f;
    std::int64_t samples = 0, stepEnd = 0;
};
} // namespace vibe::analysis
