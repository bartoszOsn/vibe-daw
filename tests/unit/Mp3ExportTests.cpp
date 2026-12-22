// T-084: export.audio format "mp3" (CBR 128/192/320 kbps through libmp3lame, ID3v2.3 title/artist, LAME/Info tag).
// AC1: the MP3 decodes (JUCE's MP3 reader) to the WAV export's duration +- 1 frame and correlates >= 0.95 with it.
//      Duration follows the ADR-095 convention: the gapless length (JUCE's length minus the encoder delay and padding
//      in the LAME tag) and the decoded signal span, not JUCE's frame-padded length.
// AC2: every frame header reports the requested bit rate; the ID3 tag holds the title (UTF-8 input, any script).
// AC3: these tests are part of the normal vibe-tests / ctest run on every platform.

#include "support/TestEngine.h"
#include "vibe/analysis/AudioExport.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr int samplesPerFrame = 1152; // MPEG-1 Layer III

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

std::string errorPathOf (CommandDispatcher& dispatcher, const json& params)
{
    const auto result = dispatcher.dispatch ("export.audio", params);
    INFO ("export.audio " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::invalidParams);
    REQUIRE (result.error().data.is_object());
    return result.error().data.at ("path").get<std::string>();
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** UTF-8 of a UTF-32 literal (universal character names keep the source file ASCII for every compiler). */
std::string utf8 (const char32_t* text)
{
    return juce::String (juce::CharPointer_UTF32 (reinterpret_cast<const juce::juce_wchar*> (text))).toStdString();
}

/** A project with one MIDI track playing the built-in synth: one clip at 0..4 beats (2 s at 120 BPM) with a chord
    (C4, E4, G4) for 1 beat, so the master has some harmonic content. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir dir;

    Fixture()
    {
        call (dispatcher, "project.new");
        const auto trackId = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id");
        pumpMessageLoop();
        call (dispatcher, "device.addInstrument", {{"trackId", trackId}});
        const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", 0}, {"length", 4}})
                              .at ("clip")
                              .at ("id");
        call (dispatcher, "notes.add",
              {{"clipId", clip},
               {"notes", json::array ({{{"pitch", 60}, {"start", 0.5}, {"length", 1}},
                                       {{"pitch", 64}, {"start", 0.5}, {"length", 1}},
                                       {{"pitch", 67}, {"start", 1.0}, {"length", 1.5}}})}});
        pumpMessageLoop();
    }
};

juce::AudioBuffer<float> readWav (const juce::File& file)
{
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (file.createInputStream().release(), true));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                     static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

struct DecodedMp3
{
    juce::AudioBuffer<float> audio;
    double sampleRate = 0.0;
    std::int64_t readerLength = 0;
};

DecodedMp3 decodeWithJuce (const juce::File& file)
{
    juce::MP3AudioFormat format;
    std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (file.createInputStream().release(), true));
    REQUIRE (reader != nullptr);
    DecodedMp3 decoded;
    decoded.sampleRate = reader->sampleRate;
    decoded.readerLength = reader->lengthInSamples;
    decoded.audio.setSize (static_cast<int> (reader->numChannels), static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&decoded.audio, 0, decoded.audio.getNumSamples(), 0, true, true));
    return decoded;
}

/** The fields of an MP3 file read by hand (independent of JUCE and of the encoder). */
struct Mp3File
{
    std::size_t audioStart = 0; ///< First byte after the ID3v2 tag.
    std::optional<juce::String> title;
    std::optional<juce::String> artist;
    std::vector<int> bitrateIndices; ///< Per frame, including the Info frame.
    std::vector<int> sampleRateIndices;
    bool infoTag = false;
    int encoderDelay = -1;
    int encoderPadding = -1;
    std::size_t trailingBytes = 0; ///< Bytes after the last whole frame (must be 0).
};

juce::String decodeUtf16Text (const std::uint8_t* p, std::size_t size)
{
    REQUIRE (size >= 3);
    REQUIRE (p[0] == 0x01); // UTF-16 with BOM
    const bool littleEndian = p[1] == 0xFF && p[2] == 0xFE;
    REQUIRE ((littleEndian || (p[1] == 0xFE && p[2] == 0xFF)));
    juce::String text;
    for (std::size_t i = 3; i + 1 < size;)
    {
        const auto unit = [&] (std::size_t at)
        { return littleEndian ? (p[at] | (p[at + 1] << 8)) : ((p[at] << 8) | p[at + 1]); };
        auto c = static_cast<std::uint32_t> (unit (i));
        i += 2;
        if (c == 0)
            break;
        if (c >= 0xD800 && c < 0xDC00)
        {
            REQUIRE (i + 1 < size);
            const auto low = static_cast<std::uint32_t> (unit (i));
            REQUIRE ((low >= 0xDC00 && low < 0xE000));
            i += 2;
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
        }
        text += juce::String::charToString (static_cast<juce::juce_wchar> (c));
    }
    return text;
}

Mp3File parseMp3 (const juce::File& file)
{
    juce::MemoryBlock block;
    REQUIRE (file.loadFileAsData (block));
    const auto* bytes = static_cast<const std::uint8_t*> (block.getData());
    const auto size = block.getSize();
    Mp3File mp3;

    // ID3v2 tag (optional): "ID3", major version, revision, flags, 28-bit syncsafe size.
    if (size >= 10 && std::memcmp (bytes, "ID3", 3) == 0)
    {
        CHECK (bytes[3] == 3); // ID3v2.3
        CHECK (bytes[5] == 0); // no unsynchronisation, extended header or experimental flag
        const auto tagSize = (static_cast<std::size_t> (bytes[6]) << 21) | (static_cast<std::size_t> (bytes[7]) << 14) |
                             (static_cast<std::size_t> (bytes[8]) << 7) | static_cast<std::size_t> (bytes[9]);
        mp3.audioStart = 10 + tagSize;
        REQUIRE (mp3.audioStart <= size);
        for (std::size_t at = 10; at + 10 <= mp3.audioStart && bytes[at] != 0;)
        {
            const std::string id (reinterpret_cast<const char*> (bytes + at), 4);
            const auto frameSize = (static_cast<std::size_t> (bytes[at + 4]) << 24) |
                                   (static_cast<std::size_t> (bytes[at + 5]) << 16) |
                                   (static_cast<std::size_t> (bytes[at + 6]) << 8) | bytes[at + 7];
            REQUIRE (at + 10 + frameSize <= mp3.audioStart);
            if (id == "TIT2")
                mp3.title = decodeUtf16Text (bytes + at + 10, frameSize);
            else if (id == "TPE1")
                mp3.artist = decodeUtf16Text (bytes + at + 10, frameSize);
            at += 10 + frameSize;
        }
    }

    // MPEG-1 Layer III frames up to the end of the file.
    static constexpr int bitrates[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static constexpr int rates[] = {44100, 48000, 32000, 0};
    std::size_t at = mp3.audioStart;
    bool first = true;
    while (at + 4 <= size)
    {
        INFO ("frame at byte " << at);
        REQUIRE (bytes[at] == 0xFF);
        REQUIRE ((bytes[at + 1] & 0xFE) == 0xFA); // sync, MPEG-1, Layer III (protection bit either way)
        const auto bitrateIndex = bytes[at + 2] >> 4;
        const auto rateIndex = (bytes[at + 2] >> 2) & 3;
        const auto padding = (bytes[at + 2] >> 1) & 1;
        REQUIRE (bitrates[bitrateIndex] > 0);
        REQUIRE (rates[rateIndex] > 0);
        mp3.bitrateIndices.push_back (bitrateIndex);
        mp3.sampleRateIndices.push_back (rateIndex);
        const auto frameBytes =
            static_cast<std::size_t> (144 * bitrates[bitrateIndex] * 1000 / rates[rateIndex] + padding);

        if (first)
        {
            // The Info tag (CBR Xing header) and the LAME extension: "LAME" + version, then 12-bit delay/padding at
            // byte 21 after "LAME".
            for (std::size_t i = at + 4; i + 24 <= std::min (size, at + frameBytes); ++i)
            {
                if (std::memcmp (bytes + i, "Info", 4) == 0)
                    mp3.infoTag = true;
                if (std::memcmp (bytes + i, "LAME", 4) == 0)
                {
                    const auto* p = bytes + i + 21;
                    mp3.encoderDelay = (p[0] << 4) | (p[1] >> 4);
                    mp3.encoderPadding = ((p[1] & 0x0F) << 8) | p[2];
                    break;
                }
            }
            first = false;
        }
        if (at + frameBytes > size)
            break;
        at += frameBytes;
    }
    mp3.trailingBytes = size - at;
    return mp3;
}

int bitrateIndexOf (int kbps)
{
    switch (kbps)
    {
    case 128:
        return 9;
    case 192:
        return 11;
    case 320:
        return 14;
    default:
        FAIL ("unexpected bit rate " << kbps);
        return 0;
    }
}

/** First and last sample index whose magnitude is above `threshold` on any channel. */
std::pair<int, int> signalSpan (const juce::AudioBuffer<float>& audio, float threshold)
{
    int first = -1;
    int last = -1;
    for (int i = 0; i < audio.getNumSamples(); ++i)
        for (int ch = 0; ch < audio.getNumChannels(); ++ch)
            if (std::abs (audio.getSample (ch, i)) > threshold)
            {
                if (first < 0)
                    first = i;
                last = i;
                break;
            }
    return {first, last};
}

/** Normalized cross-correlation of `reference` with `decoded` shifted by `lag` (decoded[i + lag] vs reference[i]),
    over all channels and the whole reference, from `begin` to `end` (reference indices). */
double correlation (const juce::AudioBuffer<float>& reference, const juce::AudioBuffer<float>& decoded, int lag,
                    int begin, int end)
{
    double ab = 0.0;
    double aa = 0.0;
    double bb = 0.0;
    for (int ch = 0; ch < reference.getNumChannels(); ++ch)
        for (int i = begin; i < end; ++i)
        {
            const auto a = static_cast<double> (reference.getSample (ch, i));
            const auto j = i + lag;
            const auto b =
                j >= 0 && j < decoded.getNumSamples() ? static_cast<double> (decoded.getSample (ch, j)) : 0.0;
            ab += a * b;
            aa += a * a;
            bb += b * b;
        }
    return aa > 0.0 && bb > 0.0 ? ab / std::sqrt (aa * bb) : 0.0;
}

/** The lag (decoder output delay) in [0, maxLag] that best aligns decoded with reference: searched on a short window
    from the signal onset, then the correlation of the whole signal at that lag. */
std::pair<int, double> bestAlignment (const juce::AudioBuffer<float>& reference,
                                      const juce::AudioBuffer<float>& decoded, int onset, int maxLag)
{
    const auto windowEnd = std::min (reference.getNumSamples(), onset + 8192);
    int bestLag = 0;
    double best = -2.0;
    for (int lag = 0; lag <= maxLag; ++lag)
    {
        const auto c = correlation (reference, decoded, lag, onset, windowEnd);
        if (c > best)
        {
            best = c;
            bestLag = lag;
        }
    }
    return {bestLag, correlation (reference, decoded, bestLag, 0, reference.getNumSamples())};
}

/** Writes a 32-bit float WAV with `channels` channels of a 1 kHz sine at `rate` (encodeMp3 tests). */
juce::File writeSineWav (const juce::File& file, double rate, int channels, int frames)
{
    juce::AudioBuffer<float> buffer (channels, frames);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < frames; ++i)
            buffer.setSample (ch, i, 0.5f * static_cast<float> (std::sin (2.0 * std::numbers::pi * 1000.0 * i / rate)));
    juce::WavAudioFormat wav;
    auto stream = file.createOutputStream();
    REQUIRE (stream != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer (
        wav.createWriterFor (stream.get(), rate, static_cast<unsigned int> (channels), 32, {}, 0));
    REQUIRE (writer != nullptr);
    juce::ignoreUnused (stream.release());
    REQUIRE (writer->writeFromAudioSampleBuffer (buffer, 0, frames));
    return file;
}
} // namespace

TEST_CASE ("T-084 AC1 exported MP3 decodes to the WAV export's duration +-1 frame and correlates >= 0.95 with it",
           "[commands][export][mp3]")
{
    struct Case
    {
        int bitrate;
        int sampleRate;
        bool song; ///< Song range (effect tail, normalize) instead of a custom range.
    };
    const auto c =
        GENERATE (Case{128, 44100, false}, Case{192, 48000, false}, Case{320, 44100, false}, Case{320, 48000, true});
    INFO ("bitrate " << c.bitrate << " kbps, " << c.sampleRate << " Hz, " << (c.song ? "song + normalize" : "0..4"));

    Fixture f;
    const auto wavFile = f.dir.file ("mix.wav");
    const auto mp3File = f.dir.file ("mix.mp3");
    json range = c.song ? json{{"normalize", true}} : json{{"start", 0}, {"end", 4}};
    json wavParams = range;
    wavParams.update (
        {{"path", pathOf (wavFile)}, {"format", "wav"}, {"bitDepth", "32f"}, {"sampleRate", c.sampleRate}});
    json mp3Params = range;
    mp3Params.update ({{"path", pathOf (mp3File)},
                       {"format", "mp3"},
                       {"bitrate", c.bitrate},
                       {"sampleRate", c.sampleRate},
                       {"title", "Mix"}});
    const auto wavResult = call (f.dispatcher, "export.audio", wavParams);
    const auto mp3Result = call (f.dispatcher, "export.audio", mp3Params);

    // The command reports the same length, tail and normalize gain as the WAV export (both trim the same render).
    const auto wavLength = wavResult.at ("lengthSamples").get<std::int64_t>();
    CHECK (mp3Result.at ("lengthSamples").get<std::int64_t>() == wavLength);
    CHECK (mp3Result.at ("tailSeconds") == wavResult.at ("tailSeconds"));
    CHECK (std::abs (mp3Result.at ("gainDb").get<double>() - wavResult.at ("gainDb").get<double>()) < 1.0e-9);
    if (!c.song)
        CHECK (wavLength == 2 * c.sampleRate); // 4 beats at 120 BPM

    // Gapless duration: JUCE's length minus the encoder delay and padding recorded in the LAME tag.
    const auto parsed = parseMp3 (mp3File);
    const auto decoded = decodeWithJuce (mp3File);
    CHECK (juce::roundToInt (decoded.sampleRate) == c.sampleRate);
    REQUIRE (decoded.audio.getNumChannels() == 2);
    REQUIRE (parsed.encoderDelay >= 0);
    REQUIRE (parsed.encoderPadding >= 0);
    const auto gaplessLength = decoded.readerLength - parsed.encoderDelay - parsed.encoderPadding;
    INFO ("WAV " << wavLength << " samples; JUCE length " << decoded.readerLength << ", LAME tag delay "
                 << parsed.encoderDelay << ", padding " << parsed.encoderPadding << " -> gapless " << gaplessLength);
    CHECK (std::abs (gaplessLength - wavLength) <= samplesPerFrame);
    CHECK (gaplessLength == wavLength); // LAME records exactly what it was given

    // Decoded signal span vs the WAV's (first to last sample above -40 dBFS).
    const auto wav = readWav (wavFile);
    REQUIRE (wav.getNumSamples() == wavLength);
    const auto wavSpan = signalSpan (wav, 0.01f);
    const auto mp3Span = signalSpan (decoded.audio, 0.01f);
    INFO ("signal span: WAV [" << wavSpan.first << ", " << wavSpan.second << "], MP3 [" << mp3Span.first << ", "
                               << mp3Span.second << "]");
    REQUIRE (wavSpan.first >= 0);
    REQUIRE (mp3Span.first >= 0);
    CHECK (std::abs ((mp3Span.second - mp3Span.first) - (wavSpan.second - wavSpan.first)) <= samplesPerFrame);

    // Same signal: correlation over the whole WAV at the decoder's output delay.
    const auto [lag, r] = bestAlignment (wav, decoded.audio, wavSpan.first, 3 * samplesPerFrame);
    INFO ("best lag " << lag << " samples, correlation " << r);
    CHECK (r >= 0.95);
    CHECK (std::abs (lag - (mp3Span.first - wavSpan.first)) <= samplesPerFrame);
}

TEST_CASE ("T-084 AC2 the MP3 frame headers report the requested bit rate and the ID3 tag contains the title",
           "[commands][export][mp3]")
{
    const auto bitrate = GENERATE (128, 192, 320);
    INFO ("bitrate " << bitrate << " kbps");
    Fixture f;
    const auto file = f.dir.file ("tagged.mp3");
    // Polish, Japanese and an emoji outside the BMP (a UTF-16 surrogate pair in the tag).
    const auto title =
        utf8 (U"Za\u017C\u00F3\u0142\u0107 g\u0119\u015Bl\u0105 ja\u017A\u0144 \u2013 \u590F\u306E\u6B4C "
              U"\U0001F3B5");
    const auto artist = utf8 (U"Bart\u0142omiej & The Vibes");
    const auto result = call (f.dispatcher, "export.audio",
                              {{"path", pathOf (file)},
                               {"format", "mp3"},
                               {"bitrate", bitrate},
                               {"sampleRate", 44100},
                               {"start", 0},
                               {"end", 4},
                               {"title", title},
                               {"artist", artist}});

    CHECK (result.at ("format") == "mp3");
    CHECK (result.at ("bitrate") == bitrate);
    CHECK_FALSE (result.contains ("bitDepth"));
    CHECK (result.at ("sampleRate") == 44100);
    CHECK (result.at ("channels") == 2);
    CHECK (result.at ("dither") == false);
    CHECK (result.at ("lengthSamples") == 88200);

    const auto mp3 = parseMp3 (file);
    REQUIRE (mp3.title.has_value());
    CHECK (mp3.title->toStdString() == title);
    REQUIRE (mp3.artist.has_value());
    CHECK (mp3.artist->toStdString() == artist);

    // Every frame (the Info frame too) is MPEG-1 Layer III at the requested constant bit rate and 44.1 kHz, the file
    // ends with a whole frame, and the first frame carries the Info + LAME tag.
    REQUIRE (mp3.bitrateIndices.size() > 2);
    CHECK (std::all_of (mp3.bitrateIndices.begin(), mp3.bitrateIndices.end(),
                        [&] (int index) { return index == bitrateIndexOf (bitrate); }));
    CHECK (std::all_of (mp3.sampleRateIndices.begin(), mp3.sampleRateIndices.end(),
                        [] (int index) { return index == 0; }));
    CHECK (mp3.trailingBytes == 0);
    CHECK (mp3.infoTag);
    CHECK (mp3.encoderDelay == 576);
    CHECK ((static_cast<int> (mp3.bitrateIndices.size()) - 1) * samplesPerFrame ==
           mp3.encoderDelay + 88200 + mp3.encoderPadding);

    // The file size matches the bit rate: bitrate * duration of all frames (within one padding byte per frame).
    const auto frames = static_cast<double> (mp3.bitrateIndices.size());
    const auto expectedAudioBytes = bitrate * 1000.0 / 8.0 * samplesPerFrame / 44100.0 * frames;
    CHECK (std::abs (static_cast<double> (file.getSize() - static_cast<juce::int64> (mp3.audioStart)) -
                     expectedAudioBytes) <= frames);

    // No temporary files are left next to it.
    CHECK (f.dir.path()
               .findChildFiles (juce::File::findFilesAndDirectories, false, "*", juce::File::FollowSymlinks::no)
               .size() == 1);
}

TEST_CASE ("T-084 an MP3 export without title and artist has no ID3 tag", "[commands][export][mp3]")
{
    Fixture f;
    const auto file = f.dir.file ("plain.mp3");
    const auto result = call (f.dispatcher, "export.audio",
                              {{"path", pathOf (file)}, {"format", "mp3"}, {"start", 0}, {"end", 4}, {"title", ""}});
    CHECK (result.at ("bitrate") == 320); // default
    CHECK (result.at ("sampleRate") == 48000);
    const auto mp3 = parseMp3 (file);
    CHECK (mp3.audioStart == 0);
    CHECK_FALSE (mp3.title.has_value());
    CHECK (std::all_of (mp3.bitrateIndices.begin(), mp3.bitrateIndices.end(), [] (int index) { return index == 14; }));
    CHECK (std::all_of (mp3.sampleRateIndices.begin(), mp3.sampleRateIndices.end(),
                        [] (int index) { return index == 1; }));
    CHECK (vibe::makeId3v2Tag ("", "").isEmpty());
}

TEST_CASE ("T-084 export.audio refuses unsupported MP3 params with invalid_params and writes nothing",
           "[commands][export][mp3]")
{
    Fixture f;
    const auto mp3 = pathOf (f.dir.file ("out.mp3"));
    const auto wav = pathOf (f.dir.file ("out.wav"));
    const json base = {{"path", mp3}, {"format", "mp3"}, {"start", 0}, {"end", 4}};
    const auto with = [&] (json extra)
    {
        auto params = base;
        params.update (extra);
        return params;
    };

    CHECK (errorPathOf (f.dispatcher, with ({{"bitrate", 256}})) == "params.bitrate");
    CHECK (errorPathOf (f.dispatcher, with ({{"bitrate", 129}})) == "params.bitrate");
    CHECK (errorPathOf (f.dispatcher, with ({{"bitrate", 64}})) == "params.bitrate");
    CHECK (errorPathOf (f.dispatcher, with ({{"sampleRate", 32000}})) == "params.sampleRate");
    CHECK (errorPathOf (f.dispatcher, with ({{"sampleRate", 22050}})) == "params.sampleRate");
    CHECK (errorPathOf (f.dispatcher, with ({{"bitDepth", "16"}})) == "params.bitDepth");
    CHECK (errorPathOf (f.dispatcher, with ({{"dither", false}})) == "params.dither");
    CHECK (errorPathOf (f.dispatcher, with ({{"path", wav}})) == "params.path"); // extension must be .mp3
    CHECK (errorPathOf (f.dispatcher, with ({{"title", "line\nbreak"}})) == "params.title");
    CHECK (errorPathOf (f.dispatcher, with ({{"artist", std::string (257, 'a')}})) == "params.artist");
    CHECK (errorPathOf (f.dispatcher, with ({{"format", "wav"}, {"path", wav}, {"bitrate", 320}})) == "params.bitrate");
    CHECK (errorPathOf (f.dispatcher, with ({{"format", "wav"}, {"path", wav}, {"title", "Song"}})) == "params.title");
    CHECK (errorPathOf (f.dispatcher, with ({{"format", "wav"}, {"path", wav}, {"artist", "Me"}})) == "params.artist");
    CHECK (errorPathOf (f.dispatcher, with ({{"format", "flac"}})) == "params.format");

    // 256 characters (here 2-byte UTF-8 each) are fine.
    std::string longTitle;
    for (int i = 0; i < 256; ++i)
        longTitle += utf8 (U"\u0119");
    call (f.dispatcher, "export.audio", with ({{"title", longTitle}}));
    CHECK (parseMp3 (f.dir.file ("out.mp3")).title->length() == 256);
    CHECK_FALSE (f.dir.file ("out.wav").exists());
}

TEST_CASE ("T-084 encodeMp3: mono, 32 kHz and unsupported input", "[export][mp3]")
{
    vibe::test::TempDir dir;

    SECTION ("a mono 32 kHz source becomes a mono MP3 at 32 kHz with the same gapless length")
    {
        const auto source = writeSineWav (dir.file ("mono.wav"), 32000.0, 1, 32000);
        vibe::Mp3EncodeOptions options;
        options.bitrateKbps = 128;
        const auto result = vibe::encodeMp3 (source, dir.file ("mono.mp3"), options);
        INFO (result.error);
        REQUIRE (result.ok);
        CHECK (result.numChannels == 1);
        CHECK (result.numSamples == 32000);
        CHECK (result.encoderDelay == 576);

        const auto mp3 = parseMp3 (dir.file ("mono.mp3"));
        CHECK (mp3.encoderDelay == result.encoderDelay);
        CHECK (mp3.encoderPadding == result.encoderPadding);
        CHECK (std::all_of (mp3.sampleRateIndices.begin(), mp3.sampleRateIndices.end(),
                            [] (int index) { return index == 2; }));
        const auto decoded = decodeWithJuce (dir.file ("mono.mp3"));
        CHECK (decoded.audio.getNumChannels() == 1);
        CHECK (decoded.readerLength - mp3.encoderDelay - mp3.encoderPadding == 32000);
    }

    SECTION ("a sample rate MPEG-1 does not have, an unsupported bit rate or a missing source fail cleanly")
    {
        const auto low = writeSineWav (dir.file ("low.wav"), 22050.0, 2, 22050);
        const auto lowResult = vibe::encodeMp3 (low, dir.file ("low.mp3"), {});
        CHECK_FALSE (lowResult.ok);
        CHECK (lowResult.error.find ("sample rate") != std::string::npos);

        const auto ok = writeSineWav (dir.file ("ok.wav"), 48000.0, 2, 4800);
        vibe::Mp3EncodeOptions options;
        options.bitrateKbps = 256;
        CHECK_FALSE (vibe::encodeMp3 (ok, dir.file ("bad.mp3"), options).ok);
        CHECK_FALSE (vibe::encodeMp3 (dir.file ("missing.wav"), dir.file ("missing.mp3"), {}).ok);
    }
}
