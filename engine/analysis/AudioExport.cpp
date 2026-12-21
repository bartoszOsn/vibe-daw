#include "vibe/analysis/AudioExport.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace vibe
{
namespace
{
constexpr int blockSize = 65536;

WavEncodeResult failure (std::string message)
{
    WavEncodeResult result;
    result.error = std::move (message);
    return result;
}

std::unique_ptr<juce::AudioFormatReader> openReader (const juce::File& file)
{
    juce::WavAudioFormat wav;
    auto stream = file.createInputStream();
    if (stream == nullptr)
        return nullptr;
    std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (stream.get(), true));
    if (reader != nullptr)
        juce::ignoreUnused (stream.release()); // owned by the reader now
    return reader;
}

/** Calls `visit (buffer, firstFrame, frames)` for consecutive blocks of `reader` from `begin` to `end`. */
template <typename Visit>
bool forEachBlock (juce::AudioFormatReader& reader, std::int64_t begin, std::int64_t end, Visit&& visit)
{
    juce::AudioBuffer<float> buffer (static_cast<int> (reader.numChannels), blockSize);
    for (auto position = begin; position < end;)
    {
        const auto frames = static_cast<int> (std::min<std::int64_t> (blockSize, end - position));
        if (!reader.read (&buffer, 0, frames, position, true, true))
            return false;
        visit (buffer, position, frames);
        position += frames;
    }
    return true;
}

/** Replaces NaN and +-inf in the first `frames` samples of every channel with 0 (a misbehaving plugin can produce
    them; they would break the normalize gain and the integer conversion). Returns how many samples it replaced. */
std::int64_t zeroNonFinite (juce::AudioBuffer<float>& buffer, int frames)
{
    std::int64_t replaced = 0;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        auto* samples = buffer.getWritePointer (ch);
        for (int i = 0; i < frames; ++i)
            if (!std::isfinite (samples[i]))
            {
                samples[i] = 0.0f;
                ++replaced;
            }
    }
    return replaced;
}

double toDb (double gain)
{
    if (!(gain > 0.0))
        return exportSilenceDb;
    return std::max (exportSilenceDb, 20.0 * std::log10 (gain));
}
} // namespace

WavEncodeResult encodeWav (const juce::File& source, const juce::File& destination, const WavEncodeOptions& options)
{
    if (options.bitDepth != 16 && options.bitDepth != 24 && options.bitDepth != 32)
        return failure ("Unsupported bit depth: " + std::to_string (options.bitDepth) + " (use 16, 24 or 32)");

    const auto reader = openReader (source);
    if (reader == nullptr)
        return failure ("Cannot read the rendered file " + source.getFullPathName().toStdString());

    const auto channels = static_cast<int> (reader->numChannels);
    const auto sourceLength = reader->lengthInSamples;
    if (channels < 1 || sourceLength < 1)
        return failure ("The rendered file is empty: " + source.getFullPathName().toStdString());

    // Every pass reads non-finite samples (NaN, +-inf) as 0, so they neither set the normalize gain nor extend the
    // tail, and the file holds 0 in their place; pass 3 counts them for the result.

    // Pass 1 (normalize only): the peak of the whole source sets the normalize gain. The tail beyond the cut found in
    // pass 2 lies below the threshold after this gain, so it never holds the peak of a normalized export.
    double gain = 1.0;
    if (options.normalize)
    {
        float sourcePeak = 0.0f;
        if (!forEachBlock (*reader, 0, sourceLength,
                           [&] (juce::AudioBuffer<float>& buffer, std::int64_t, int frames)
                           {
                               juce::ignoreUnused (zeroNonFinite (buffer, frames));
                               for (int ch = 0; ch < channels; ++ch)
                                   sourcePeak = std::max (sourcePeak, buffer.getMagnitude (ch, 0, frames));
                           }))
            return failure ("Cannot read the rendered file " + source.getFullPathName().toStdString());

        if (sourcePeak > 0.0f)
            gain = juce::Decibels::decibelsToGain (exportNormalizeTargetDb, -1000.0) / static_cast<double> (sourcePeak);
    }

    // Pass 2: the effect tail ends after the last frame at or above the threshold (after gain).
    auto length = sourceLength;
    if (options.tailStartSample)
    {
        const auto tailStart = std::clamp<std::int64_t> (*options.tailStartSample, 0, sourceLength);
        const auto threshold = juce::Decibels::decibelsToGain (exportTailThresholdDb, -1000.0) / gain;
        std::int64_t end = tailStart;
        if (!forEachBlock (*reader, tailStart, sourceLength,
                           [&] (juce::AudioBuffer<float>& buffer, std::int64_t first, int frames)
                           {
                               juce::ignoreUnused (zeroNonFinite (buffer, frames));
                               for (int ch = 0; ch < channels; ++ch)
                               {
                                   const auto* samples = buffer.getReadPointer (ch);
                                   for (int i = frames - 1; i >= 0; --i)
                                       if (std::abs (static_cast<double> (samples[i])) >= threshold)
                                       {
                                           end = std::max (end, first + i + 1);
                                           break;
                                       }
                               }
                           }))
            return failure ("Cannot read the rendered file " + source.getFullPathName().toStdString());
        length = end;
    }
    if (length < 1)
        return failure ("Nothing to export: the range is empty");

    auto stream = destination.createOutputStream();
    if (stream == nullptr)
        return failure ("Cannot create " + destination.getFullPathName().toStdString());
    // createOutputStream appends to an existing file.
    if (!stream->setPosition (0) || !stream->truncate().wasOk())
        return failure ("Cannot overwrite " + destination.getFullPathName().toStdString());

    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (
        stream.get(), reader->sampleRate, static_cast<unsigned int> (channels), options.bitDepth, {}, 0));
    if (writer == nullptr)
        return failure ("Cannot write a " + std::to_string (options.bitDepth) + "-bit WAV to " +
                        destination.getFullPathName().toStdString());
    juce::ignoreUnused (stream.release()); // owned by the writer now

    const bool isFloat = options.bitDepth == 32;
    const bool dither = options.dither && !isFloat;
    // Integer samples: k = round(x * 2^(bits-1)) clamped to [-2^(bits-1), 2^(bits-1) - 1]; JUCE's writer takes them
    // left-aligned in 32-bit ints (k << (32 - bits)), JUCE's reader reads them back as k / 2^(bits-1).
    const double scale = std::ldexp (1.0, options.bitDepth - 1);
    const int shift = 32 - options.bitDepth;
    juce::Random random (options.ditherSeed);

    double peak = 0.0;
    std::int64_t nonFinite = 0;
    std::vector<std::vector<int>> integers (static_cast<std::size_t> (channels),
                                            std::vector<int> (isFloat ? 0 : blockSize));
    std::vector<const int*> integerPointers (static_cast<std::size_t> (channels) + 1, nullptr);
    bool writeFailed = false;

    const bool read = forEachBlock (
        *reader, 0, length,
        [&] (juce::AudioBuffer<float>& buffer, std::int64_t, int frames)
        {
            if (writeFailed)
                return;
            nonFinite += zeroNonFinite (buffer, frames);
            for (int ch = 0; ch < channels; ++ch)
            {
                auto* samples = buffer.getWritePointer (ch);
                for (int i = 0; i < frames; ++i)
                {
                    const auto value = static_cast<double> (samples[i]) * gain;
                    peak = std::max (peak, std::abs (value));
                    samples[i] = static_cast<float> (value);
                }
            }

            if (isFloat)
            {
                writeFailed = !writer->writeFromAudioSampleBuffer (buffer, 0, frames);
                return;
            }

            const double lowest = -scale;
            const double highest = scale - 1.0;
            // Interleaved over channels per frame so the dither sequence does not depend on the block size.
            for (int i = 0; i < frames; ++i)
                for (int ch = 0; ch < channels; ++ch)
                {
                    auto value = static_cast<double> (buffer.getSample (ch, i)) * scale;
                    if (dither)
                        value += static_cast<double> (random.nextFloat()) - static_cast<double> (random.nextFloat());
                    const auto quantized = std::clamp (std::round (value), lowest, highest);
                    integers[static_cast<std::size_t> (ch)][static_cast<std::size_t> (i)] =
                        static_cast<int> (static_cast<std::uint32_t> (static_cast<std::int32_t> (quantized)) << shift);
                }
            for (int ch = 0; ch < channels; ++ch)
                integerPointers[static_cast<std::size_t> (ch)] = integers[static_cast<std::size_t> (ch)].data();
            writeFailed = !writer->write (integerPointers.data(), frames);
        });

    const bool flushed = writer->flush();
    writer.reset(); // writes the final header and closes the file

    if (!read)
        return failure ("Cannot read the rendered file " + source.getFullPathName().toStdString());
    if (writeFailed || !flushed)
        return failure ("Cannot write " + destination.getFullPathName().toStdString() + " (disk full?)");

    WavEncodeResult result;
    result.ok = true;
    result.numSamples = length;
    result.tailSamples =
        options.tailStartSample ? length - std::clamp<std::int64_t> (*options.tailStartSample, 0, length) : 0;
    result.numChannels = channels;
    result.sampleRate = reader->sampleRate;
    result.gainDb = juce::exactlyEqual (gain, 1.0) ? 0.0 : 20.0 * std::log10 (gain);
    result.peakDb = toDb (peak);
    result.dithered = dither;
    result.nonFiniteSamples = nonFinite;
    return result;
}
} // namespace vibe
