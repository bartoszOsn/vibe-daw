#include "vibe/model/AudioPeaks.h"

#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"

#include <algorithm>
#include <cmath>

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
/** Peaks of the content [startSeconds, startSeconds + lengthBeats) at the clip's speed and gain. */
ClipPeaks contentPeaks (tracktion::WaveAudioClip& clip, const PeakSummary& summary, double startSeconds,
                        double lengthBeats, double pointsPerBeat, std::int64_t points)
{
    const auto beatsPerSecond = beatsPerSecondAt (clip);
    const auto gain = static_cast<double> (juce::Decibels::decibelsToGain (clipGainDb (clip), -1000.0));
    const auto length = summary.lengthInSamples;
    const auto channels = static_cast<std::size_t> (summary.numChannels());

    ClipPeaks result;
    result.points = points;
    result.minima.assign (channels, std::vector<double> (static_cast<std::size_t> (points), 0.0));
    result.maxima.assign (channels, std::vector<double> (static_cast<std::size_t> (points), 0.0));

    // Sample position in the file of a beat position in the content (single tempo, ADR-040). Song time is `stretch`
    // times file time in a warped clip (T-132).
    const auto samplesPerSecond = summary.sampleRate / contentStretch (clip);
    const auto sampleAt = [&] (double beat) { return (startSeconds + beat / beatsPerSecond) * samplesPerSecond; };

    for (std::int64_t i = 0; i < points; ++i)
    {
        const auto fromBeat = static_cast<double> (i) / pointsPerBeat;
        const auto toBeat = std::max (fromBeat, std::min (static_cast<double> (i + 1) / pointsPerBeat, lengthBeats));

        // Samples [first, last) of the bucket; at least one. The tolerance keeps float noise from adding a sample.
        const auto first = static_cast<std::int64_t> (std::floor (sampleAt (fromBeat) + 1.0e-6));
        auto last = static_cast<std::int64_t> (std::ceil (sampleAt (toBeat) - 1.0e-6));
        if (last <= first)
            last = first + 1;
        if (first >= length || last <= 0)
            continue; // entirely outside the file: silence

        const auto firstBlock = static_cast<std::size_t> (std::max<std::int64_t> (first, 0) / peakBlockSize);
        const auto lastBlock = static_cast<std::size_t> ((std::min (last, length) - 1) / peakBlockSize);
        const bool partlySilent = first < 0 || last > length; // parts beyond the file count as silence

        const auto index = static_cast<std::size_t> (i);
        for (std::size_t ch = 0; ch < channels; ++ch)
        {
            const auto& minima = summary.minima[ch];
            const auto& maxima = summary.maxima[ch];
            auto low = *std::min_element (minima.begin() + static_cast<std::ptrdiff_t> (firstBlock),
                                          minima.begin() + static_cast<std::ptrdiff_t> (lastBlock + 1));
            auto high = *std::max_element (maxima.begin() + static_cast<std::ptrdiff_t> (firstBlock),
                                           maxima.begin() + static_cast<std::ptrdiff_t> (lastBlock + 1));
            if (partlySilent)
            {
                low = std::min (low, 0.0f);
                high = std::max (high, 0.0f);
            }
            result.minima[ch][index] = roundPeak (gain * static_cast<double> (low));
            result.maxima[ch][index] = roundPeak (gain * static_cast<double> (high));
        }
    }
    return result;
}
} // namespace

ClipPeaks clipPeaks (tracktion::WaveAudioClip& clip, const PeakSummary& summary, double pointsPerBeat,
                     std::int64_t points)
{
    const auto span = clipSpan (clip);
    return contentPeaks (clip, summary, clip.getPosition().getOffset().inSeconds(), span.end - span.start,
                         pointsPerBeat, points);
}

ClipPeaks clipLoopPeaks (tracktion::WaveAudioClip& clip, const PeakSummary& summary, double pointsPerBeat,
                         std::int64_t points)
{
    const auto loop = clipLoop (clip).value_or (ClipLoop{});
    return contentPeaks (clip, summary, loop.start / beatsPerSecondAt (clip), loop.length, pointsPerBeat, points);
}
} // namespace vibe::model
