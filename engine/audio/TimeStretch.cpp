#include "vibe/audio/TimeStretch.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <rubberband/RubberBandStretcher.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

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
} // namespace

std::int64_t stretchedLength (std::int64_t sourceSamples, double timeRatio) noexcept
{
    return static_cast<std::int64_t> (std::llround (static_cast<double> (sourceSamples) * timeRatio));
}

StretchResult stretchAudioFile (const juce::File& source, const juce::File& destination,
                                const StretchSettings& settings, const std::atomic<bool>& cancel,
                                std::atomic<std::int64_t>& samplesDone)
{
    const auto timeRatio = settings.timeRatio;
    if (!(timeRatio > 0.0) || !std::isfinite (timeRatio) || !std::isfinite (settings.semitones))
        return failure ("Invalid stretch ratio");

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (source));
    if (reader == nullptr || reader->numChannels == 0 || !(reader->sampleRate > 0.0))
        return failure ("Cannot read " + source.getFullPathName().toStdString());

    const auto channels = static_cast<int> (reader->numChannels);
    const auto sourceSamples = static_cast<std::int64_t> (reader->lengthInSamples);
    const auto targetSamples = stretchedLength (sourceSamples, timeRatio);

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

    using Stretcher = RubberBand::RubberBandStretcher;
    // The rate only tunes the analysis; the library supports this range.
    const auto tuningRate = std::clamp (reader->sampleRate, 8000.0, 192000.0);
    Stretcher stretcher (static_cast<size_t> (std::llround (tuningRate)), static_cast<size_t> (channels),
                         std::make_shared<SilentLogger>(),
                         Stretcher::OptionProcessOffline | Stretcher::OptionEngineFiner, timeRatio,
                         std::exp2 (settings.semitones / 12.0));
    stretcher.setExpectedInputDuration (static_cast<size_t> (sourceSamples));
    stretcher.setMaxProcessSize (static_cast<size_t> (blockSize));

    juce::AudioBuffer<float> input (channels, blockSize);
    juce::AudioBuffer<float> output (channels, blockSize);
    std::int64_t written = 0;

    // Writes what the stretcher has ready, never more than the target length.
    const auto writeAvailable = [&]
    {
        for (int ready = stretcher.available(); ready > 0; ready = stretcher.available())
        {
            const auto got = static_cast<int> (stretcher.retrieve (output.getArrayOfWritePointers(),
                                                                   static_cast<size_t> (std::min (ready, blockSize))));
            if (got <= 0)
                break;
            const auto use = static_cast<int> (std::min<std::int64_t> (got, targetSamples - written));
            if (use > 0 && !writer->writeFromAudioSampleBuffer (output, 0, use))
                return false;
            written += std::max (0, use);
        }
        return true;
    };

    // The R3 engine needs no study pass: the ratio is constant and it knows the expected length.
    for (std::int64_t position = 0; position < sourceSamples; position += blockSize)
    {
        if (cancel.load (std::memory_order_relaxed))
            return cancelledResult();
        const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, sourceSamples - position));
        if (!reader->read (&input, 0, count, position, true, true))
            return failure ("Cannot read " + source.getFullPathName().toStdString());
        stretcher.process (input.getArrayOfReadPointers(), static_cast<size_t> (count),
                           position + count >= sourceSamples);
        samplesDone.store (position + count, std::memory_order_relaxed);
        if (!writeAvailable())
            return writeFailure ("Cannot write the stretched copy (disk full?)");
    }

    // Exactly the target length, so positions in the copy never depend on the stretcher's rounding.
    output.clear();
    while (written < targetSamples)
    {
        const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, targetSamples - written));
        if (!writer->writeFromAudioSampleBuffer (output, 0, count))
            return writeFailure ("Cannot write the stretched copy (disk full?)");
        written += count;
    }

    if (!writer->flush())
        return writeFailure ("Cannot write the stretched copy (disk full?)");
    writer.reset(); // closes the file
    if (!temporary.overwriteTargetFileWithTemporary())
        return writeFailure ("Cannot write " + destination.getFullPathName().toStdString());

    StretchResult result;
    result.ok = true;
    return result;
}
} // namespace vibe::audio
