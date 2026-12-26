#include "vibe/analysis/AudioExport.h"

#include <lame.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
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

/** Calls `visit (buffer, firstFrame, frames)` for consecutive blocks of `reader` from `begin` to `end`. Throws
    TaskCancelled between two of them if `control` says so. */
template <typename Visit>
bool forEachBlock (juce::AudioFormatReader& reader, std::int64_t begin, std::int64_t end, const TaskControl* control,
                   Visit&& visit)
{
    juce::AudioBuffer<float> buffer (static_cast<int> (reader.numChannels), blockSize);
    for (auto position = begin; position < end;)
    {
        if (control != nullptr)
            control->throwIfCancelled();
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

/** Passes 1 and 2 shared by every encoder: sets `gain` (normalize) and `length` (frames to write: the whole source,
    or up to the end of the effect tail). Returns an error message on failure. */
std::optional<std::string> planExport (juce::AudioFormatReader& reader, const juce::File& source, bool normalize,
                                       std::optional<std::int64_t> tailStartSample, const TaskControl* control,
                                       double& gain, std::int64_t& length)
{
    const auto channels = static_cast<int> (reader.numChannels);
    const auto sourceLength = reader.lengthInSamples;

    // Every pass reads non-finite samples (NaN, +-inf) as 0, so they neither set the normalize gain nor extend the
    // tail, and the file holds 0 in their place; the writing pass counts them for the result.

    // Pass 1 (normalize only): the peak of the whole source sets the normalize gain. The tail beyond the cut found in
    // pass 2 lies below the threshold after this gain, so it never holds the peak of a normalized export.
    gain = 1.0;
    if (normalize)
    {
        float sourcePeak = 0.0f;
        if (!forEachBlock (reader, 0, sourceLength, control,
                           [&] (juce::AudioBuffer<float>& buffer, std::int64_t, int frames)
                           {
                               juce::ignoreUnused (zeroNonFinite (buffer, frames));
                               for (int ch = 0; ch < channels; ++ch)
                                   sourcePeak = std::max (sourcePeak, buffer.getMagnitude (ch, 0, frames));
                           }))
            return "Cannot read the rendered file " + source.getFullPathName().toStdString();

        if (sourcePeak > 0.0f)
            gain = juce::Decibels::decibelsToGain (exportNormalizeTargetDb, -1000.0) / static_cast<double> (sourcePeak);
    }

    // Pass 2: the effect tail ends after the last frame at or above the threshold (after gain).
    length = sourceLength;
    if (tailStartSample)
    {
        const auto tailStart = std::clamp<std::int64_t> (*tailStartSample, 0, sourceLength);
        const auto threshold = juce::Decibels::decibelsToGain (exportTailThresholdDb, -1000.0) / gain;
        std::int64_t end = tailStart;
        if (!forEachBlock (reader, tailStart, sourceLength, control,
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
            return "Cannot read the rendered file " + source.getFullPathName().toStdString();
        length = end;
    }
    if (length < 1)
        return std::string ("Nothing to export: the range is empty");
    return std::nullopt;
}
} // namespace

WavEncodeResult encodeWav (const juce::File& source, const juce::File& destination, const WavEncodeOptions& options,
                           const TaskControl* control)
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

    double gain = 1.0;
    std::int64_t length = 0;
    if (auto error = planExport (*reader, source, options.normalize, options.tailStartSample, control, gain, length))
        return failure (std::move (*error));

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
        *reader, 0, length, control,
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

namespace
{
struct LameCloser
{
    void operator() (lame_global_flags* flags) const noexcept { lame_close (flags); }
};
using LamePtr = std::unique_ptr<lame_global_flags, LameCloser>;

void appendBigEndian32 (juce::MemoryBlock& block, std::uint32_t value)
{
    const unsigned char bytes[] = {static_cast<unsigned char> (value >> 24), static_cast<unsigned char> (value >> 16),
                                   static_cast<unsigned char> (value >> 8), static_cast<unsigned char> (value)};
    block.append (bytes, sizeof (bytes));
}

/** An ID3v2.3 text frame: encoding 1 (UTF-16 with a little-endian BOM), no terminator. */
void appendTextFrame (juce::MemoryBlock& tag, const char* id, const std::string& utf8)
{
    const auto text = juce::String::fromUTF8 (utf8.data(), static_cast<int> (utf8.size()));
    juce::MemoryBlock body;
    const unsigned char header[] = {0x01, 0xFF, 0xFE};
    body.append (header, sizeof (header));
    const auto appendUnit = [&body] (std::uint32_t unit)
    {
        const unsigned char bytes[] = {static_cast<unsigned char> (unit & 0xFF),
                                       static_cast<unsigned char> ((unit >> 8) & 0xFF)};
        body.append (bytes, sizeof (bytes));
    };
    for (auto p = text.getCharPointer(); !p.isEmpty();)
    {
        const auto codePoint = static_cast<std::uint32_t> (p.getAndAdvance());
        if (codePoint >= 0x10000)
        {
            const auto value = codePoint - 0x10000;
            appendUnit (0xD800 + (value >> 10));
            appendUnit (0xDC00 + (value & 0x3FF));
        }
        else
        {
            appendUnit (codePoint);
        }
    }

    tag.append (id, 4);
    appendBigEndian32 (tag, static_cast<std::uint32_t> (body.getSize()));
    const unsigned char flags[] = {0, 0};
    tag.append (flags, sizeof (flags));
    tag.append (body.getData(), body.getSize());
}

bool isMpeg1SampleRate (int sampleRate)
{
    return sampleRate == 32000 || sampleRate == 44100 || sampleRate == 48000;
}
} // namespace

juce::MemoryBlock makeId3v2Tag (const std::string& titleUtf8, const std::string& artistUtf8)
{
    juce::MemoryBlock frames;
    if (!titleUtf8.empty())
        appendTextFrame (frames, "TIT2", titleUtf8);
    if (!artistUtf8.empty())
        appendTextFrame (frames, "TPE1", artistUtf8);
    if (frames.isEmpty())
        return {};

    // Header: "ID3", version 2.3.0, no flags, size of everything after the header as a 28-bit syncsafe integer.
    const auto size = static_cast<std::uint32_t> (frames.getSize());
    const unsigned char header[] = {'I',
                                    'D',
                                    '3',
                                    0x03,
                                    0x00,
                                    0x00,
                                    static_cast<unsigned char> ((size >> 21) & 0x7F),
                                    static_cast<unsigned char> ((size >> 14) & 0x7F),
                                    static_cast<unsigned char> ((size >> 7) & 0x7F),
                                    static_cast<unsigned char> (size & 0x7F)};
    juce::MemoryBlock tag (header, sizeof (header));
    tag.append (frames.getData(), frames.getSize());
    return tag;
}

WavEncodeResult encodeMp3 (const juce::File& source, const juce::File& destination, const Mp3EncodeOptions& options,
                           const TaskControl* control)
{
    if (std::find (std::begin (exportMp3Bitrates), std::end (exportMp3Bitrates), options.bitrateKbps) ==
        std::end (exportMp3Bitrates))
        return failure ("Unsupported MP3 bit rate: " + std::to_string (options.bitrateKbps) +
                        " kbps (use 128, 192 or 320)");

    const auto reader = openReader (source);
    if (reader == nullptr)
        return failure ("Cannot read the rendered file " + source.getFullPathName().toStdString());

    const auto channels = static_cast<int> (reader->numChannels);
    const auto sourceLength = reader->lengthInSamples;
    if (channels < 1 || sourceLength < 1)
        return failure ("The rendered file is empty: " + source.getFullPathName().toStdString());
    if (channels > 2)
        return failure ("MP3 holds at most 2 channels, the render has " + std::to_string (channels));
    const auto sampleRate = juce::roundToInt (reader->sampleRate);
    if (!isMpeg1SampleRate (sampleRate) || !juce::exactlyEqual (reader->sampleRate, static_cast<double> (sampleRate)))
        return failure ("Unsupported MP3 sample rate: " + juce::String (reader->sampleRate).toStdString() +
                        " Hz (use 32000, 44100 or 48000)");

    double gain = 1.0;
    std::int64_t length = 0;
    if (auto error = planExport (*reader, source, options.normalize, options.tailStartSample, control, gain, length))
        return failure (std::move (*error));

    // CBR MPEG-1 Layer III at the render's rate (out rate set explicitly, so LAME never resamples), joint stereo,
    // with the Info/LAME tag frame (encoder delay and padding for gapless playback). No ID3 from LAME (we write it).
    LamePtr lame (lame_init());
    if (lame == nullptr)
        return failure ("Cannot start the MP3 encoder (out of memory?)");
    const bool configured =
        lame_set_in_samplerate (lame.get(), sampleRate) == 0 && lame_set_out_samplerate (lame.get(), sampleRate) == 0 &&
        lame_set_num_channels (lame.get(), channels) == 0 &&
        lame_set_mode (lame.get(), channels == 2 ? JOINT_STEREO : MONO) == 0 &&
        lame_set_VBR (lame.get(), vbr_off) == 0 && lame_set_brate (lame.get(), options.bitrateKbps) == 0 &&
        lame_set_bWriteVbrTag (lame.get(), 1) == 0;
    lame_set_write_id3tag_automatic (lame.get(), 0);
    if (!configured || lame_init_params (lame.get()) != 0 || lame_get_brate (lame.get()) != options.bitrateKbps ||
        lame_get_out_samplerate (lame.get()) != sampleRate)
        return failure ("The MP3 encoder rejected " + std::to_string (options.bitrateKbps) + " kbps at " +
                        std::to_string (sampleRate) + " Hz");

    auto stream = destination.createOutputStream();
    if (stream == nullptr)
        return failure ("Cannot create " + destination.getFullPathName().toStdString());
    // createOutputStream appends to an existing file.
    if (!stream->setPosition (0) || !stream->truncate().wasOk())
        return failure ("Cannot overwrite " + destination.getFullPathName().toStdString());

    const auto writeFailure = [&destination]
    { return failure ("Cannot write " + destination.getFullPathName().toStdString() + " (disk full?)"); };

    const auto id3 = makeId3v2Tag (options.title, options.artist);
    if (!id3.isEmpty() && !stream->write (id3.getData(), id3.getSize()))
        return writeFailure();
    const auto audioStart = stream->getPosition();

    // Worst case from lame.h: 1.25 * samples + 7200 bytes per encode call (flush needs at most 7200).
    std::vector<unsigned char> mp3 (static_cast<std::size_t> (blockSize) + blockSize / 4 + 7200);
    const auto mp3Size = static_cast<int> (mp3.size());

    double peak = 0.0;
    std::int64_t nonFinite = 0;
    bool encodeFailed = false;
    bool writeFailed = false;
    const bool read =
        forEachBlock (*reader, 0, length, control,
                      [&] (juce::AudioBuffer<float>& buffer, std::int64_t, int frames)
                      {
                          if (encodeFailed || writeFailed)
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
                          const auto bytes = lame_encode_buffer_ieee_float (
                              lame.get(), buffer.getReadPointer (0),
                              channels == 2 ? buffer.getReadPointer (1) : nullptr, frames, mp3.data(), mp3Size);
                          if (bytes < 0)
                              encodeFailed = true;
                          else if (bytes > 0)
                              writeFailed = !stream->write (mp3.data(), static_cast<std::size_t> (bytes));
                      });
    if (!read)
        return failure ("Cannot read the rendered file " + source.getFullPathName().toStdString());
    if (encodeFailed)
        return failure ("The MP3 encoder failed");
    if (writeFailed)
        return writeFailure();

    const auto flushed = lame_encode_flush (lame.get(), mp3.data(), mp3Size);
    if (flushed < 0)
        return failure ("The MP3 encoder failed while flushing");
    if (flushed > 0 && !stream->write (mp3.data(), static_cast<std::size_t> (flushed)))
        return writeFailure();

    // The first frame LAME wrote is a placeholder of the tag frame's size; overwrite it with the final tag.
    const auto tagSize = lame_get_lametag_frame (lame.get(), mp3.data(), mp3.size());
    if (tagSize == 0 || tagSize > mp3.size())
        return failure ("The MP3 encoder produced no LAME tag frame");
    if (!stream->setPosition (audioStart) || !stream->write (mp3.data(), tagSize))
        return writeFailure();
    stream->flush();
    if (stream->getStatus().failed())
        return writeFailure();
    stream.reset();

    WavEncodeResult result;
    result.ok = true;
    result.numSamples = length;
    result.tailSamples =
        options.tailStartSample ? length - std::clamp<std::int64_t> (*options.tailStartSample, 0, length) : 0;
    result.numChannels = channels;
    result.sampleRate = reader->sampleRate;
    result.gainDb = juce::exactlyEqual (gain, 1.0) ? 0.0 : 20.0 * std::log10 (gain);
    result.peakDb = toDb (peak);
    result.dithered = false;
    result.nonFiniteSamples = nonFinite;
    result.encoderDelay = lame_get_encoder_delay (lame.get());
    result.encoderPadding = lame_get_encoder_padding (lame.get());
    return result;
}
} // namespace vibe
