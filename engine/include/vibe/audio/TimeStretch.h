#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace vibe::audio
{
/**
    Time stretching of a whole audio file (T-132, docs/decisions/T-132.md): the same sound at the same pitch,
   `timeRatio` times as long. Uses Rubber Band's R3 engine in offline mode. Not for the audio thread: it allocates and
   reads and writes files. The signal is streamed, so memory use does not depend on the file length.
*/

/** Outcome of stretchAudioFile(). */
struct StretchResult
{
    bool ok = false;
    bool cancelled = false; ///< stopped because `cancel` was set
    std::string error;      ///< why it failed, if neither ok nor cancelled
};

/** Length in samples of a file of `sourceSamples` stretched by `timeRatio`. */
[[nodiscard]] std::int64_t stretchedLength (std::int64_t sourceSamples, double timeRatio) noexcept;

/** Writes `source` (WAV, AIFF or FLAC) stretched by `timeRatio` (> 0) to `destination`: a 32-bit float WAV with the
   same sample rate and channels and exactly stretchedLength() samples, in which source position t is at t * timeRatio.
    `destination` appears only when it is complete. Any thread; returns early when `cancel` becomes true. */
[[nodiscard]] StretchResult stretchAudioFile (const juce::File& source, const juce::File& destination, double timeRatio,
                                              const std::atomic<bool>& cancel);
} // namespace vibe::audio
