// T-092: libmp3lame (LAME 3.100) built as a separate shared library (third_party/lame/, docs/THIRD_PARTY.md).
// AC2: 1 s of a 440 Hz sine encoded at 192 kbps through the LAME API decodes with JUCE's MP3 reader to 1 s ± 1 frame
// (JUCE's reader is not gapless; see the test for how encoder delay and padding are accounted for).
// AC3 (in-process part): the engine reports the LAME version of the loaded library and the licence files are in
// licenses/ next to the test binary (the shared-library dependency itself is shown with ldd / dumpbin).

#include "support/TestEngine.h"
#include "vibe/EngineInfo.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_test_macros.hpp>

#include <lame.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr int sampleRate = 44100;
constexpr int samplesPerFrame = 1152; // MPEG-1 Layer III
constexpr int bitrateKbps = 192;
constexpr double sineHz = 440.0;

struct LameCloser
{
    void operator() (lame_global_flags* flags) const noexcept { lame_close (flags); }
};
using LamePtr = std::unique_ptr<lame_global_flags, LameCloser>;

struct EncodedMp3
{
    juce::MemoryBlock bytes;
    int encoderDelay = 0;
    int encoderPadding = 0;
    int frames = 0;
};

// Encodes `samples` (mono, 44.1 kHz) as CBR MP3 the way an exporter writes a file: the audio frames, then the
// LAME/Info tag frame written over the placeholder frame LAME reserves at the start of the stream.
EncodedMp3 encodeMonoCbr (const std::vector<float>& samples, int kbps)
{
    LamePtr lame (lame_init());
    REQUIRE (lame != nullptr);
    REQUIRE (lame_set_in_samplerate (lame.get(), sampleRate) == 0);
    REQUIRE (lame_set_out_samplerate (lame.get(), sampleRate) == 0);
    REQUIRE (lame_set_num_channels (lame.get(), 1) == 0);
    REQUIRE (lame_set_mode (lame.get(), MONO) == 0);
    REQUIRE (lame_set_VBR (lame.get(), vbr_off) == 0);
    REQUIRE (lame_set_brate (lame.get(), kbps) == 0);
    REQUIRE (lame_set_bWriteVbrTag (lame.get(), 1) == 0);
    REQUIRE (lame_init_params (lame.get()) == 0);
    REQUIRE (lame_get_brate (lame.get()) == kbps);

    // Worst case from lame.h: 1.25 * samples + 7200 bytes.
    std::vector<unsigned char> buffer (samples.size() + samples.size() / 4 + 7200);
    EncodedMp3 result;

    const auto encoded =
        lame_encode_buffer_ieee_float (lame.get(), samples.data(), nullptr, static_cast<int> (samples.size()),
                                       buffer.data(), static_cast<int> (buffer.size()));
    REQUIRE (encoded >= 0);
    result.bytes.append (buffer.data(), static_cast<size_t> (encoded));

    const auto flushed = lame_encode_flush (lame.get(), buffer.data(), static_cast<int> (buffer.size()));
    REQUIRE (flushed >= 0);
    result.bytes.append (buffer.data(), static_cast<size_t> (flushed));

    const auto tagSize = lame_get_lametag_frame (lame.get(), buffer.data(), buffer.size());
    REQUIRE (tagSize > 0);
    REQUIRE (tagSize <= result.bytes.getSize());
    result.bytes.copyFrom (buffer.data(), 0, tagSize);

    result.encoderDelay = lame_get_encoder_delay (lame.get());
    result.encoderPadding = lame_get_encoder_padding (lame.get());
    result.frames = lame_get_frameNum (lame.get());
    return result;
}

// Encoder delay and padding (12 bits each) from the LAME tag in the first (Info) frame: 21 bytes after "LAME".
std::pair<int, int> readLameTagDelayAndPadding (const juce::MemoryBlock& mp3)
{
    const auto* bytes = static_cast<const std::uint8_t*> (mp3.getData());
    const auto size = static_cast<int> (std::min<size_t> (mp3.getSize(), 2048));
    for (int i = 0; i + 24 <= size; ++i)
    {
        if (bytes[i] == 'L' && bytes[i + 1] == 'A' && bytes[i + 2] == 'M' && bytes[i + 3] == 'E')
        {
            const auto* p = bytes + i + 21;
            return {(p[0] << 4) | (p[1] >> 4), ((p[1] & 0x0F) << 8) | p[2]};
        }
    }
    FAIL ("no LAME tag in the first frame");
    return {};
}

// Positive-going zero crossings per second over [start, end).
double zeroCrossingRate (const juce::AudioBuffer<float>& audio, int start, int end)
{
    const auto* data = audio.getReadPointer (0);
    int crossings = 0;
    for (int i = start + 1; i < end; ++i)
        if (data[i - 1] < 0.0f && data[i] >= 0.0f)
            ++crossings;
    return crossings * static_cast<double> (sampleRate) / (end - start);
}
} // namespace

TEST_CASE ("T-092 AC2 a 1 s 440 Hz sine encoded at 192 kbps with libmp3lame decodes with JUCE to 1 s +- 1 frame",
           "[lame][mp3]")
{
    std::vector<float> sine (sampleRate);
    for (size_t i = 0; i < sine.size(); ++i)
        sine[i] = 0.5f * static_cast<float> (
                             std::sin (2.0 * std::numbers::pi * sineHz * static_cast<double> (i) / sampleRate));

    const auto mp3 = encodeMonoCbr (sine, bitrateKbps);
    INFO ("MP3 bytes " << mp3.bytes.getSize() << ", audio frames " << mp3.frames << ", encoder delay "
                       << mp3.encoderDelay << ", padding " << mp3.encoderPadding);

    // The stream is CBR 192 kbps: every frame header carries bitrate index 11 (MPEG-1 Layer III), and the size is
    // 192 kbit/s * (frames + the tag frame) * 1152 / 44100 Hz (within one padding byte per frame).
    const auto* bytes = static_cast<const std::uint8_t*> (mp3.bytes.getData());
    REQUIRE (mp3.bytes.getSize() > 4);
    CHECK (bytes[0] == 0xFF);
    CHECK ((bytes[1] & 0xFE) == 0xFA);  // sync, MPEG-1, Layer III
    CHECK ((bytes[2] >> 4) == 11);      // 192 kbps
    CHECK (((bytes[2] >> 2) & 3) == 0); // 44100 Hz
    const auto totalFrames = mp3.frames + 1;
    const auto expectedBytes = bitrateKbps * 1000.0 / 8.0 * samplesPerFrame / sampleRate * totalFrames;
    CHECK (std::abs (static_cast<double> (mp3.bytes.getSize()) - expectedBytes) <= totalFrames);

    // Gapless bookkeeping: frames hold exactly delay + 1 s + padding samples.
    CHECK (mp3.frames * samplesPerFrame == mp3.encoderDelay + sampleRate + mp3.encoderPadding);

    // Decode the file with JUCE's MP3 reader.
    vibe::test::TempDir dir;
    const auto file = dir.file ("sine-440hz-1s-192k.mp3");
    REQUIRE (file.replaceWithData (mp3.bytes.getData(), mp3.bytes.getSize()));

    juce::MP3AudioFormat format;
    std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (file.createInputStream().release(), true));
    REQUIRE (reader != nullptr);
    CHECK (juce::roundToInt (reader->sampleRate) == sampleRate);
    CHECK (reader->numChannels == 1);

    // MP3 frames always carry the encoder delay (576 samples here) and the padding up to the last frame (here more
    // than one frame), and JUCE's reader is not gapless: it reports whole frames (40 * 1152 = 46080 samples). The
    // LAME tag at the start of the file records delay and padding, so a gapless decoder plays exactly the encoded
    // samples. "Decodes to 1 s +- 1 frame" is checked on what the reader actually returns:
    //  (a) the decoded audio contains a sine of 1 s +- 1 frame (first to last sample above -26 dBFS);
    //  (b) JUCE's length minus the delay and padding stored in the file's LAME tag is 1 s +- 1 frame;
    //  (c) the reader returns at least 1 s and no more than the delay + padding (< 2 frames) on top.
    const auto length = reader->lengthInSamples;
    const auto tag = readLameTagDelayAndPadding (mp3.bytes);
    INFO ("JUCE length " << length << " samples; LAME tag delay " << tag.first << ", padding " << tag.second);
    CHECK (length == static_cast<juce::int64> (mp3.frames) * samplesPerFrame);
    CHECK (tag.first == mp3.encoderDelay);
    CHECK (tag.second == mp3.encoderPadding);
    const auto gaplessLength = length - tag.first - tag.second;
    CHECK (gaplessLength >= sampleRate - samplesPerFrame);
    CHECK (gaplessLength <= sampleRate + samplesPerFrame);
    CHECK (length >= sampleRate);
    CHECK (length < sampleRate + 2 * samplesPerFrame);

    juce::AudioBuffer<float> decoded (1, static_cast<int> (length));
    REQUIRE (reader->read (&decoded, 0, static_cast<int> (length), 0, true, false));
    const auto* data = decoded.getReadPointer (0);
    int first = -1;
    int last = -1;
    for (int i = 0; i < decoded.getNumSamples(); ++i)
    {
        if (std::abs (data[i]) > 0.05f)
        {
            if (first < 0)
                first = i;
            last = i;
        }
    }
    INFO ("sine found in decoded samples [" << first << ", " << last << "]");
    REQUIRE (first >= 0);
    const auto sineLength = last - first + 1;
    CHECK (sineLength >= sampleRate - samplesPerFrame);
    CHECK (sineLength <= sampleRate + samplesPerFrame);

    // And it is the encoded sine: 440 zero crossings per second, level within 0.5 dB, away from the edges.
    const auto start = first + sampleRate / 4;
    const auto end = first + 3 * sampleRate / 4;
    REQUIRE (end <= length);
    CHECK (std::abs (zeroCrossingRate (decoded, start, end) - sineHz) <= 4.0);
    const auto rmsDb = juce::Decibels::gainToDecibels (decoded.getRMSLevel (0, start, end - start));
    const auto expectedRmsDb = juce::Decibels::gainToDecibels (0.5f / std::numbers::sqrt2_v<float>);
    CHECK (std::abs (rmsDb - expectedRmsDb) <= 0.5f);
}

TEST_CASE ("T-092 AC3 the engine reports the LAME version of the linked libmp3lame", "[lame][version]")
{
    CHECK (std::string (get_lame_short_version()) == "3.100");
    CHECK (vibe::dependencyVersions().find ("LAME 3.100") != std::string::npos);
}

TEST_CASE ("T-092 AC3 the LAME licence text and source pointer are in licenses/ next to the binaries", "[lame]")
{
    const auto licenses =
        juce::File::getSpecialLocation (juce::File::currentExecutableFile).getSiblingFile ("licenses");
    const auto copying = licenses.getChildFile ("LAME-COPYING.txt");
    const auto notes = licenses.getChildFile ("LAME-LICENSE.txt");
    const auto source = licenses.getChildFile ("LAME-SOURCE.txt");
    REQUIRE (copying.existsAsFile());
    REQUIRE (notes.existsAsFile());
    REQUIRE (source.existsAsFile());
    CHECK (copying.loadFileAsString().contains ("GNU LIBRARY GENERAL PUBLIC LICENSE"));
    const auto pointer = source.loadFileAsString();
    CHECK (pointer.contains ("LAME version: 3.100"));
    CHECK (pointer.contains ("https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz"));
    CHECK (pointer.contains ("ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e"));
}
