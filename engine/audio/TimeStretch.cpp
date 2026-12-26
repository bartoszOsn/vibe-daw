#include "vibe/audio/TimeStretch.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <rubberband/RubberBandStretcher.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace vibe::audio
{
namespace
{
/** Samples given to the stretcher at once (also the granularity of cancelling). */
constexpr int blockSize = 4096;

/** Sends Rubber Band's messages (it prints warnings to stderr by default) nowhere. */
struct SilentLogger final : RubberBand::RubberBandStretcher::Logger
{
    void log (const char*) override {}
    void log (const char*, double) override {}
    void log (const char*, double, double) override {}
};

StretchResult failure (std::string message)
{
    StretchResult result;
    result.error = std::move (message);
    return result;
}

StretchResult cancelledResult()
{
    StretchResult result;
    result.cancelled = true;
    return result;
}

std::unique_ptr<juce::AudioFormatWriter> makeWriter (const juce::File& file, double sampleRate, unsigned int channels)
{
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    if (stream == nullptr)
        return nullptr;
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer (
        format.createWriterFor (stream.get(), sampleRate, channels, 32, {}, 0)); // 32-bit WAV = float
    if (writer != nullptr)
        juce::ignoreUnused (stream.release()); // owned by the writer now
    return writer;
}
/** With a map: how much more of the source each part is stretched with on both sides, so that it begins and ends like a
    part of the whole; more than half of the stretcher's window. */
constexpr double surroundSeconds = 0.05;
constexpr double crossfadeSeconds = 0.005;

/** A part of the source with one ratio, in samples. */
struct Part
{
    std::int64_t from = 0, to = 0;             ///< source
    std::int64_t targetFrom = 0, targetTo = 0; ///< copy
    double ratio = 1.0;
    std::int64_t feedFrom = 0, feedTo = 0; ///< what the stretcher gets of the source
    bool plainCopy = false;                ///< neither stretched nor pitched
};

/** The parts of the copy, in order and without gaps from the first one on. */
std::vector<Part> partsOf (const StretchSettings& settings, std::int64_t sourceSamples, double sampleRate)
{
    if (settings.map.empty())
        return {{0, sourceSamples, 0, stretchedLength (sourceSamples, settings.timeRatio), settings.timeRatio, 0,
                 sourceSamples, false}};

    const auto toSamples = [sampleRate] (double seconds)
    { return static_cast<std::int64_t> (std::llround (seconds * sampleRate)); };
    const auto surround = toSamples (surroundSeconds);
    std::vector<Part> parts;
    for (std::size_t i = 1; i < settings.map.size(); ++i)
    {
        auto start = settings.map[i - 1];
        const auto& end = settings.map[i];
        const auto ratio = (end.target - start.target) / (end.source - start.source);
        if (start.target < 0.0)
            start = {start.source - start.target / ratio, 0.0};
        Part part;
        part.from = std::clamp<std::int64_t> (toSamples (start.source), 0, sourceSamples);
        part.to = i + 1 == settings.map.size() ? sourceSamples
                                               : std::clamp<std::int64_t> (toSamples (end.source), 0, sourceSamples);
        part.targetFrom = toSamples (start.target);
        part.targetTo = toSamples (end.target);
        part.ratio = ratio;
        if (part.to <= part.from || part.targetTo <= part.targetFrom)
            continue; // before target 0, or shorter than a sample
        const auto change = (end.target - start.target) - (end.source - start.source);
        part.plainCopy = std::abs (change) * sampleRate < 0.5 && juce::exactlyEqual (settings.semitones, 0.0);
        part.feedFrom = std::max<std::int64_t> (0, part.from - surround);
        part.feedTo = std::min (sourceSamples, part.to + surround);
        parts.push_back (part);
    }
    return parts;
}

/** Writes the parts of a copy one after the other, each crossfaded with the end of the one before. */
class JoinedOutput
{
public:
    JoinedOutput (juce::AudioFormatWriter& writerToUse, int channels, int longestFade)
        : writer (writerToUse)
        , held (channels, longestFade + blockSize)
        , fadeCapacity (longestFade)
    {
    }

    /** The next part starts with `count` samples that overlap the end of the last one; count <= numHeld(). */
    void beginPart (int count)
    {
        fade = count;
        faded = 0;
    }

    [[nodiscard]] int numHeld() const noexcept { return numInHeld; }

    /** False if the file cannot be written. */
    bool add (const juce::AudioBuffer<float>& samples, int start, int count)
    {
        for (; faded < fade && count > 0; ++faded, ++start, --count)
        {
            const auto gain = static_cast<float> (faded + 1) / static_cast<float> (fade + 1);
            const auto position = numInHeld - fade + faded;
            for (int ch = 0; ch < held.getNumChannels(); ++ch)
                held.setSample (ch, position,
                                held.getSample (ch, position) * (1.0f - gain) + samples.getSample (ch, start) * gain);
        }
        while (count > 0)
        {
            const auto now = std::min (count, blockSize);
            for (int ch = 0; ch < held.getNumChannels(); ++ch)
                held.copyFrom (ch, numInHeld, samples, ch, start, now);
            numInHeld += now;
            start += now;
            count -= now;
            if (!write (numInHeld - fadeCapacity))
                return false;
        }
        return true;
    }

    bool finish() { return write (numInHeld) && writer.flush(); }

private:
    bool write (int count)
    {
        if (count <= 0)
            return true;
        if (!writer.writeFromAudioSampleBuffer (held, 0, count))
            return false;
        numInHeld -= count;
        for (int ch = 0; ch < held.getNumChannels(); ++ch)
            std::memmove (held.getWritePointer (ch), held.getReadPointer (ch, count),
                          sizeof (float) * static_cast<std::size_t> (numInHeld));
        return true;
    }

    juce::AudioFormatWriter& writer;
    juce::AudioBuffer<float> held;
    const int fadeCapacity;
    int numInHeld = 0, fade = 0, faded = 0;
};

enum class PartResult
{
    ok,
    cancelled,
    cannotRead,
    cannotWrite,
};

/** Makes one part of the copy, beginning `fade` samples early. */
class PartRenderer
{
public:
    PartRenderer (juce::AudioFormatReader& readerToUse, JoinedOutput& outputToUse, double semitones,
                  const std::atomic<bool>& cancelFlag, std::atomic<std::int64_t>& progress)
        : reader (readerToUse)
        , output (outputToUse)
        , pitchScale (std::exp2 (semitones / 12.0))
        , cancel (cancelFlag)
        , samplesDone (progress)
        , input (static_cast<int> (readerToUse.numChannels), blockSize)
        , stretched (static_cast<int> (readerToUse.numChannels), blockSize)
    {
    }

    PartResult render (const Part& part, int fade)
    {
        const auto result = part.plainCopy ? copy (part, fade) : stretch (part, fade);
        if (result == PartResult::ok)
            samplesDone.store (part.to, std::memory_order_relaxed);
        return result;
    }

private:
    PartResult copy (const Part& part, int fade)
    {
        const auto total = part.targetTo - part.targetFrom + fade;
        for (std::int64_t done = 0; done < total; done += blockSize)
        {
            if (cancel.load (std::memory_order_relaxed))
                return PartResult::cancelled;
            const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, total - done));
            if (!reader.read (&input, 0, count, part.from - fade + done, true, true))
                return PartResult::cannotRead;
            if (!output.add (input, 0, count))
                return PartResult::cannotWrite;
        }
        return PartResult::ok;
    }

    PartResult stretch (const Part& part, int fade)
    {
        using Stretcher = RubberBand::RubberBandStretcher;
        // The rate only tunes the analysis; the library supports this range.
        const auto tuningRate = std::clamp (reader.sampleRate, 8000.0, 192000.0);
        Stretcher stretcher (static_cast<size_t> (std::llround (tuningRate)), static_cast<size_t> (reader.numChannels),
                             std::make_shared<SilentLogger>(),
                             Stretcher::OptionProcessOffline | Stretcher::OptionEngineFiner, part.ratio, pitchScale);
        stretcher.setExpectedInputDuration (static_cast<size_t> (part.feedTo - part.feedFrom));
        stretcher.setMaxProcessSize (static_cast<size_t> (blockSize));

        auto toSkip = stretchedLength (part.from - part.feedFrom, part.ratio) - fade;
        auto toWrite = part.targetTo - part.targetFrom + fade;

        // Writes what the stretcher has ready, never more than the length of the part.
        const auto writeAvailable = [&]
        {
            for (int ready = stretcher.available(); ready > 0; ready = stretcher.available())
            {
                const auto got = static_cast<int> (stretcher.retrieve (
                    stretched.getArrayOfWritePointers(), static_cast<size_t> (std::min (ready, blockSize))));
                if (got <= 0)
                    break;
                const auto skip = static_cast<int> (std::min<std::int64_t> (got, toSkip));
                toSkip -= skip;
                const auto use = static_cast<int> (std::min<std::int64_t> (got - skip, toWrite));
                if (use > 0 && !output.add (stretched, skip, use))
                    return false;
                toWrite -= use;
            }
            return true;
        };

        // The R3 engine needs no study pass: the ratio is constant and it knows the expected length.
        for (auto position = part.feedFrom; position < part.feedTo && toWrite > 0; position += blockSize)
        {
            if (cancel.load (std::memory_order_relaxed))
                return PartResult::cancelled;
            const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, part.feedTo - position));
            if (!reader.read (&input, 0, count, position, true, true))
                return PartResult::cannotRead;
            stretcher.process (input.getArrayOfReadPointers(), static_cast<size_t> (count),
                               position + count >= part.feedTo);
            samplesDone.store (std::clamp (position + count, part.from, part.to), std::memory_order_relaxed);
            if (!writeAvailable())
                return PartResult::cannotWrite;
        }

        // Exactly the target length, so positions in the copy never depend on the stretcher's rounding.
        stretched.clear();
        while (toWrite > 0)
        {
            const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, toWrite));
            if (!output.add (stretched, 0, count))
                return PartResult::cannotWrite;
            toWrite -= count;
        }
        return PartResult::ok;
    }

    juce::AudioFormatReader& reader;
    JoinedOutput& output;
    const double pitchScale;
    const std::atomic<bool>& cancel;
    std::atomic<std::int64_t>& samplesDone;
    juce::AudioBuffer<float> input, stretched;
};

bool isValidMap (const std::vector<TimeMapPoint>& map)
{
    if (map.empty())
        return true;
    if (map.size() < 2 || !std::all_of (map.begin(), map.end(), [] (const auto& point)
                                        { return std::isfinite (point.source) && std::isfinite (point.target); }))
        return false;
    for (std::size_t i = 1; i < map.size(); ++i)
        if (!(map[i].source > map[i - 1].source && map[i].target > map[i - 1].target))
            return false;
    return map.back().target > 0.0;
}
} // namespace

std::int64_t stretchedLength (std::int64_t sourceSamples, double timeRatio) noexcept
{
    return static_cast<std::int64_t> (std::llround (static_cast<double> (sourceSamples) * timeRatio));
}

double stretchWork (const StretchSettings& settings, std::int64_t sourceSamples, double sampleRate)
{
    double work = 0.0;
    for (const auto& part : partsOf (settings, sourceSamples, sampleRate))
    {
        // To raise the pitch, the audio is made that much longer and then played that much faster.
        const auto stretched = part.ratio * std::exp2 (settings.semitones / 12.0);
        if (!part.plainCopy)
            work += static_cast<double> (part.feedTo - part.feedFrom) * std::max ({1.0, part.ratio, stretched});
    }
    return work;
}

StretchResult stretchAudioFile (const juce::File& source, const juce::File& destination,
                                const StretchSettings& settings, const std::atomic<bool>& cancel,
                                std::atomic<std::int64_t>& samplesDone)
{
    if (!(settings.timeRatio > 0.0) || !std::isfinite (settings.timeRatio) || !std::isfinite (settings.semitones) ||
        !isValidMap (settings.map))
        return failure ("Invalid stretch ratio");

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (source));
    if (reader == nullptr || reader->numChannels == 0 || !(reader->sampleRate > 0.0))
        return failure ("Cannot read " + source.getFullPathName().toStdString());

    const auto channels = static_cast<int> (reader->numChannels);
    const auto parts = partsOf (settings, static_cast<std::int64_t> (reader->lengthInSamples), reader->sampleRate);
    const auto targetSamples = parts.empty() ? 0 : parts.back().targetTo;

    const auto bytesNeeded = targetSamples * channels * static_cast<std::int64_t> (sizeof (float));
    const auto writeFailure = [bytesNeeded] (std::string message)
    {
        auto result = failure (std::move (message));
        result.writeFailed = true;
        result.bytesNeeded = bytesNeeded;
        return result;
    };
    if (const auto bytesFree = destination.getParentDirectory().getBytesFreeOnVolume();
        bytesFree > 0 && bytesNeeded > bytesFree)
        return writeFailure ("Not enough disk space for a stretched copy (" + std::to_string (bytesNeeded / 1000000) +
                             " MB needed)");

    juce::TemporaryFile temporary (destination, juce::TemporaryFile::useHiddenFile);
    auto writer = makeWriter (temporary.getFile(), reader->sampleRate, reader->numChannels);
    if (writer == nullptr)
        return writeFailure ("Cannot write " + destination.getFullPathName().toStdString());

    const auto longestFade = static_cast<int> (std::lround (crossfadeSeconds * reader->sampleRate));
    JoinedOutput output (*writer, channels, longestFade);
    if (!parts.empty() && parts.front().targetFrom > 0) // the source begins later
    {
        juce::AudioBuffer<float> silence (channels, blockSize);
        silence.clear();
        for (auto left = parts.front().targetFrom; left > 0; left -= blockSize)
        {
            if (cancel.load (std::memory_order_relaxed))
                return cancelledResult();
            if (!output.add (silence, 0, static_cast<int> (std::min<std::int64_t> (blockSize, left))))
                return writeFailure ("Cannot write the stretched copy (disk full?)");
        }
    }

    PartRenderer renderer (*reader, output, settings.semitones, cancel, samplesDone);
    std::int64_t lengthBefore = 0; // of the part before
    for (const auto& part : parts)
    {
        const auto early = part.plainCopy ? part.from : stretchedLength (part.from - part.feedFrom, part.ratio);
        const auto fade = static_cast<int> (
            std::min ({static_cast<std::int64_t> (std::min (longestFade, output.numHeld())), lengthBefore / 2, early}));
        output.beginPart (fade);
        switch (renderer.render (part, fade))
        {
        case PartResult::ok:
            break;
        case PartResult::cancelled:
            return cancelledResult();
        case PartResult::cannotRead:
            return failure ("Cannot read " + source.getFullPathName().toStdString());
        case PartResult::cannotWrite:
            return writeFailure ("Cannot write the stretched copy (disk full?)");
        }
        lengthBefore = part.targetTo - part.targetFrom;
    }

    if (!output.finish())
        return writeFailure ("Cannot write the stretched copy (disk full?)");
    writer.reset(); // closes the file
    if (!temporary.overwriteTargetFileWithTemporary())
        return writeFailure ("Cannot write " + destination.getFullPathName().toStdString());

    StretchResult result;
    result.ok = true;
    return result;
}
} // namespace vibe::audio
