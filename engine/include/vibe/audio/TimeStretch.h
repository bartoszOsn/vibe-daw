#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace vibe::audio
{
/**
    Time stretching and pitch shifting of a whole audio file (T-132, T-133): the same sound, `timeRatio` times as long
   and `semitones` higher, one independent of the other. Uses Rubber Band's R3 engine in offline mode. Not for the audio
   thread: it allocates and reads and writes files. The signal is streamed, so memory use does not depend on the file
   length.
*/

/** What a stretched copy sounds like compared with its source. */
struct StretchSettings
{
    double timeRatio = 1.0; ///< > 0
    double semitones = 0.0; ///< may be fractional
};

/** Outcome of stretchAudioFile(). */
struct StretchResult
{
    bool ok = false;
    bool cancelled = false;       ///< stopped because `cancel` was set
    std::string error;            ///< why it failed, if neither ok nor cancelled
    bool writeFailed = false;     ///< the copy could not be written: more disk space may help
    std::int64_t bytesNeeded = 0; ///< size of the copy, if known
};

/** Length in samples of a file of `sourceSamples` stretched by `timeRatio`. */
[[nodiscard]] std::int64_t stretchedLength (std::int64_t sourceSamples, double timeRatio) noexcept;

/** Writes `source` (WAV, AIFF or FLAC) stretched by `settings` to `destination`: a 32-bit float WAV with the
   same sample rate and channels and exactly stretchedLength() samples, in which source position t is at t * timeRatio.
    `destination` appears only when it is complete. Any thread; returns early when `cancel` becomes true. Counts the
    source samples it has processed in `samplesDone`. */
[[nodiscard]] StretchResult stretchAudioFile (const juce::File& source, const juce::File& destination,
                                              const StretchSettings& settings, const std::atomic<bool>& cancel,
                                              std::atomic<std::int64_t>& samplesDone);
} // namespace vibe::audio
