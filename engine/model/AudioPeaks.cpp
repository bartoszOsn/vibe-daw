#include "vibe/model/AudioPeaks.h"

#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/Clips.h"
#include "vibe/model/WarpMarkers.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace vibe::model
{
namespace
{
AudioFileFailure peakFailure (AudioFileError error, std::string message, const juce::File& file)
{
    return AudioFileFailure{error, std::move (message), file.getFullPathName().toStdString()};
}

/** Samples read per chunk while building a summary (a multiple of peakBlockSize). */
constexpr int readChunkSamples = peakBlockSize * 1024;

double roundPeak (double value)
{
    const auto rounded = std::round (value * 1.0e6) / 1.0e6;
    return rounded == 0.0 ? 0.0 : rounded; // no -0
}
} // namespace

std::size_t PeakSummary::sizeInBytes() const noexcept
{
    return sizeof (float) * 2 * numBlocks() * static_cast<std::size_t> (numChannels());
}

std::variant<PeakSummary, AudioFileFailure> readPeakSummary (const juce::File& file)
{
    if (!file.existsAsFile())
        return peakFailure (AudioFileError::notFound, "Audio file does not exist", file);

    const auto reader = createAudioFileReader (file);
    if (reader == nullptr)
        return peakFailure (AudioFileError::unsupported, "Not a readable WAV, AIFF or FLAC file", file);

    const auto channels = static_cast<int> (reader->numChannels);
    const auto length = reader->lengthInSamples;
    if (channels <= 0 || !(reader->sampleRate > 0.0) || length < 0)
        return peakFailure (AudioFileError::unsupported, "Corrupt audio file (no sample rate or channels)", file);

    PeakSummary summary;
    summary.sampleRate = reader->sampleRate;
    summary.lengthInSamples = length;
    const auto blocks = static_cast<std::size_t> ((length + peakBlockSize - 1) / peakBlockSize);
    summary.minima.assign (static_cast<std::size_t> (channels), std::vector<float> (blocks, 0.0f));
    summary.maxima.assign (static_cast<std::size_t> (channels), std::vector<float> (blocks, 0.0f));

    juce::AudioBuffer<float> chunk (channels, readChunkSamples);
    for (std::int64_t position = 0; position < length; position += readChunkSamples)
    {
        const auto count = static_cast<int> (std::min<std::int64_t> (readChunkSamples, length - position));
        if (!reader->read (&chunk, 0, count, position, true, true))
            return peakFailure (AudioFileError::ioError, "Cannot read the audio file", file);

        const auto firstBlock = static_cast<std::size_t> (position / peakBlockSize);
        for (int ch = 0; ch < channels; ++ch)
        {
            const auto* samples = chunk.getReadPointer (ch);
            auto& minima = summary.minima[static_cast<std::size_t> (ch)];
            auto& maxima = summary.maxima[static_cast<std::size_t> (ch)];
            for (int start = 0, block = 0; start < count; start += peakBlockSize, ++block)
            {
                const auto range = juce::FloatVectorOperations::findMinAndMax (samples + start,
                                                                               std::min (peakBlockSize, count - start));
                minima[firstBlock + static_cast<std::size_t> (block)] = range.getStart();
                maxima[firstBlock + static_cast<std::size_t> (block)] = range.getEnd();
            }
        }
    }
    return summary;
}

std::variant<std::shared_ptr<const PeakSummary>, AudioFileFailure> AudioPeakCache::get (const juce::File& file)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto path = file.getFullPathName().toStdString();
    const auto fileSize = file.getSize();
    const auto modified = file.getLastModificationTime().toMilliseconds();

    const auto found = std::find_if (entries.begin(), entries.end(), [&] (const Entry& e) { return e.path == path; });
    if (found != entries.end())
    {
        if (found->fileSize == fileSize && found->modified == modified)
        {
            ++counters.hits;
            entries.splice (entries.begin(), entries, found); // most recently used first
            return entries.front().summary;
        }
        entries.erase (found); // the file changed: read it again
    }

    ++counters.fileReads;
    auto read = readPeakSummary (file);
    if (auto* failure = std::get_if<AudioFileFailure> (&read))
        return *failure;

    auto summary = std::make_shared<const PeakSummary> (std::move (std::get<PeakSummary> (read)));
    entries.push_front (Entry{path, fileSize, modified, summary});

    // Drop least recently used summaries beyond the budget, but always keep the one just read.
    std::size_t total = 0;
    for (const auto& entry : entries)
        total += entry.summary->sizeInBytes();
    while (total > byteBudget && entries.size() > 1)
    {
        total -= entries.back().summary->sizeInBytes();
        entries.pop_back();
    }
    return summary;
}

std::int64_t peakPointCount (double lengthBeats, double pointsPerBeat)
{
    const auto exact = lengthBeats * pointsPerBeat;
    return static_cast<std::int64_t> (std::ceil (exact - 1.0e-9 * std::max (1.0, exact)));
}

namespace
{
/** Reads the peaks of a clip's content, at the clip's speed and gain, from the summary of its file. */
class ContentReader
{
public:
    ContentReader (tracktion::WaveAudioClip& clip, const PeakSummary& summaryToRead, double contentStartSeconds)
        : summary (summaryToRead)
        , startSeconds (contentStartSeconds)
        , beatsPerSecond (beatsPerSecondAt (clip))
        // Song time is not file time in a warped clip (T-132, T-134).
        , toContent (contentMap (clip))
        , gain (static_cast<double> (juce::Decibels::decibelsToGain (clipGainDb (clip), -1000.0)))
        , extents (static_cast<std::size_t> (summaryToRead.numChannels()))
    {
    }

    /** Includes the content [fromBeat, toBeat), in beats from the content start, in the current bucket. */
    void add (double fromBeat, double toBeat)
    {
        const auto length = summary.lengthInSamples;
        // Samples [first, last); at least one. The tolerance keeps float noise from adding a sample.
        const auto first = static_cast<std::int64_t> (std::floor (sampleAt (fromBeat) + 1.0e-6));
        auto last = static_cast<std::int64_t> (std::ceil (sampleAt (toBeat) - 1.0e-6));
        if (last <= first)
            last = first + 1;

        if (first < 0 || last > length) // parts beyond the file count as silence
            for (auto& extent : extents)
                extent.include (0.0f, 0.0f);
        if (first >= length || last <= 0)
            return;

        const auto firstBlock = static_cast<std::ptrdiff_t> (std::max<std::int64_t> (first, 0) / peakBlockSize);
        const auto endBlock = static_cast<std::ptrdiff_t> ((std::min (last, length) - 1) / peakBlockSize + 1);
        for (std::size_t ch = 0; ch < extents.size(); ++ch)
        {
            const auto& minima = summary.minima[ch];
            const auto& maxima = summary.maxima[ch];
            extents[ch].include (*std::min_element (minima.begin() + firstBlock, minima.begin() + endBlock),
                                 *std::max_element (maxima.begin() + firstBlock, maxima.begin() + endBlock));
        }
    }

    /** Writes the current bucket as point `index` and begins the next one. */
    void finishBucket (ClipPeaks& peaks, std::size_t index)
    {
        for (std::size_t ch = 0; ch < extents.size(); ++ch)
        {
            peaks.minima[ch][index] = roundPeak (gain * static_cast<double> (extents[ch].low));
            peaks.maxima[ch][index] = roundPeak (gain * static_cast<double> (extents[ch].high));
            extents[ch] = {};
        }
    }

private:
    struct Extent
    {
        float low = std::numeric_limits<float>::max();
        float high = std::numeric_limits<float>::lowest();

        void include (float newLow, float newHigh)
        {
            low = std::min (low, newLow);
            high = std::max (high, newHigh);
        }
    };

    /** Sample position in the file of a beat position in the content (single tempo, ADR-040). */
    [[nodiscard]] double sampleAt (double beat) const
    {
        return toContent.sourceAt (startSeconds + beat / beatsPerSecond) * summary.sampleRate;
    }

    const PeakSummary& summary;
    double startSeconds, beatsPerSecond;
    audio::TimeMap toContent;
    double gain;
    std::vector<Extent> extents; // by channel
};

/** `points` buckets of 1/pointsPerBeat beats over `lengthBeats`; addBucket (from, to) adds the content of one. */
template <typename AddBucket>
ClipPeaks makePeaks (ContentReader& reader, const PeakSummary& summary, double lengthBeats, double pointsPerBeat,
                     std::int64_t points, AddBucket&& addBucket)
{
    const std::vector<double> silence (static_cast<std::size_t> (points), 0.0);
    ClipPeaks result;
    result.points = points;
    result.minima.assign (static_cast<std::size_t> (summary.numChannels()), silence);
    result.maxima = result.minima;

    for (std::int64_t i = 0; i < points; ++i)
    {
        const auto fromBeat = static_cast<double> (i) / pointsPerBeat;
        const auto toBeat = std::max (fromBeat, std::min (static_cast<double> (i + 1) / pointsPerBeat, lengthBeats));
        addBucket (fromBeat, toBeat);
        reader.finishBucket (result, static_cast<std::size_t> (i));
    }
    return result;
}
} // namespace

ClipPeaks clipPeaks (tracktion::WaveAudioClip& clip, const PeakSummary& summary, double pointsPerBeat,
                     std::int64_t points)
{
    const auto span = clipSpan (clip);
    const auto lengthBeats = span.end - span.start;
    const auto loop = clipLoop (clip);
    if (!loop)
    {
        ContentReader reader (clip, summary, clip.getPosition().getOffset().inSeconds());
        return makePeaks (reader, summary, lengthBeats, pointsPerBeat, points,
                          [&reader] (double from, double to) { reader.add (from, to); });
    }

    // T-120. A bucket plays the end of one repeat and the start of the next, or, if it is long, the whole loop.
    ContentReader reader (clip, summary, loop->start / beatsPerSecondAt (clip));
    return makePeaks (reader, summary, lengthBeats, pointsPerBeat, points,
                      [&reader, &loop] (double from, double to)
                      {
                          constexpr double tolerance = 1.0e-9; // beats
                          if (to - from >= loop->length - tolerance)
                              return reader.add (0.0, loop->length);
                          const auto repeat = std::floor ((from + loop->offset + tolerance) / loop->length);
                          const auto start = std::max (0.0, from + loop->offset - repeat * loop->length);
                          const auto end = to + loop->offset - repeat * loop->length;
                          reader.add (start, std::min (end, loop->length));
                          if (end > loop->length + tolerance)
                              reader.add (0.0, end - loop->length);
                      });
}

ClipPeaks clipLoopPeaks (tracktion::WaveAudioClip& clip, const PeakSummary& summary, double pointsPerBeat,
                         std::int64_t points)
{
    const auto loop = clipLoop (clip).value_or (ClipLoop{});
    ContentReader reader (clip, summary, loop.start / beatsPerSecondAt (clip));
    return makePeaks (reader, summary, loop.length, pointsPerBeat, points,
                      [&reader] (double from, double to) { reader.add (from, to); });
}
} // namespace vibe::model
