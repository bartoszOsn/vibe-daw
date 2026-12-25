#pragma once

#include "vibe/model/AudioFiles.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace vibe::model
{
/**
    Waveform peaks of audio clips (T-023, clip.getPeaks).

    The first request for an audio file reads it once and keeps a peak summary in memory: the minimum and maximum
    sample value of every block of `peakBlockSize` samples, per channel. Requests then build their buckets from
    the summary, so a bucket's min/max covers the blocks it overlaps (up to peakBlockSize - 1 samples more than the
    bucket on each side). The cache is engine-owned (CommandContext) and in memory only, so it is no file written
    at a caller-chosen path (ADR-021 `mutates` rule). Message thread only.
*/

/** Samples per summary block (1.3 ms at 48 kHz). */
inline constexpr int peakBlockSize = 64;

/** Peak summary of one audio file. */
struct PeakSummary
{
    double sampleRate = 0.0;
    std::int64_t lengthInSamples = 0;
    /** minima[channel][block], maxima[channel][block]; every channel has numBlocks() entries. */
    std::vector<std::vector<float>> minima;
    std::vector<std::vector<float>> maxima;

    [[nodiscard]] int numChannels() const noexcept { return static_cast<int> (minima.size()); }
    [[nodiscard]] std::size_t numBlocks() const noexcept { return minima.empty() ? 0 : minima.front().size(); }
    [[nodiscard]] std::size_t sizeInBytes() const noexcept;
};

/** Reads `file` (WAV/AIFF/FLAC, format from the content) and builds its peak summary. */
[[nodiscard]] std::variant<PeakSummary, AudioFileFailure> readPeakSummary (const juce::File& file);

/**
    Peak summaries by audio file. An entry is keyed by the absolute path and checked against the file's size and
    modification time on every lookup (a cheap stat, no read), so a changed file is read again. Least recently used
    entries are dropped once the summaries exceed `maxBytes` (the newest entry always stays).
*/
class AudioPeakCache final
{
public:
    static constexpr std::size_t defaultMaxBytes = std::size_t{64} * 1024 * 1024;

    explicit AudioPeakCache (std::size_t maxBytes = defaultMaxBytes) noexcept
        : byteBudget (maxBytes)
    {
    }

    /** The summary of `file`, read on a miss. */
    [[nodiscard]] std::variant<std::shared_ptr<const PeakSummary>, AudioFileFailure> get (const juce::File& file);

    struct Stats
    {
        std::int64_t hits = 0;      ///< lookups answered from the cache
        std::int64_t fileReads = 0; ///< files read (misses, including failed reads)
    };
    [[nodiscard]] Stats stats() const noexcept { return counters; }

    [[nodiscard]] std::size_t size() const noexcept { return entries.size(); }

private:
    struct Entry
    {
        std::string path;
        std::int64_t fileSize = 0;
        std::int64_t modified = 0;
        std::shared_ptr<const PeakSummary> summary;
    };

    std::size_t byteBudget;
    std::list<Entry> entries; // most recently used first
    Stats counters;
};

/** Peaks of an audio clip: per channel, min and max per bucket (see clip.getPeaks). */
struct ClipPeaks
{
    std::int64_t points = 0;
    std::vector<std::vector<double>> minima; // [channel][point]
    std::vector<std::vector<double>> maxima;
};

/** Number of buckets for a clip of `lengthBeats` at `pointsPerBeat`: ceil(lengthBeats * pointsPerBeat), ignoring
    floating-point noise below 1e-9 of a point. */
[[nodiscard]] std::int64_t peakPointCount (double lengthBeats, double pointsPerBeat);

/** Peaks of `clip` (offset, length and gain as the clip plays) from `summary`, `points` buckets of
    1/pointsPerBeat beats, the last one cut at the clip end. A looped clip has the peaks of all its repeats (T-120).
    Values are rounded to 1e-6. */
[[nodiscard]] ClipPeaks clipPeaks (tracktion::WaveAudioClip& clip, const PeakSummary& summary, double pointsPerBeat,
                                   std::int64_t points);

/** The same for one whole pass of the loop of a looped `clip`: `points` buckets from the loop start, the last one cut
   at the loop end (T-219). */
[[nodiscard]] ClipPeaks clipLoopPeaks (tracktion::WaveAudioClip& clip, const PeakSummary& summary, double pointsPerBeat,
                                       std::int64_t points);
} // namespace vibe::model
