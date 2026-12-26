// T-083: export.audio (WAV export of the master: bit depth, ranges incl. the song's effect tail, normalize, dither).
// AC1: header + match with the offline render within 1 LSB. AC2: loop length. AC3: normalize to -0.1 dBFS.
// AC4: invalid path / existing folder -> structured errors. encodeWav (the WAV writer step) is tested directly too.
// Non-finite render samples (NaN/inf) are written as 0 and counted in nonFiniteSamples (review finding #1).

#include "support/TestEngine.h"
#include "vibe/analysis/AudioExport.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

CommandResult callExpectingError (CommandDispatcher& dispatcher, std::string_view method, const json& params,
                                  ErrorCode expected)
{
    auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    return result;
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

std::string errorPath (const CommandResult& result)
{
    REQUIRE (result.error().data.is_object());
    return result.error().data.at ("path").get<std::string>();
}

/** A project with one MIDI track playing the built-in synth: one clip at 0..4 beats (2 s at 120 BPM) with C4 at
    `noteStart` for 1 beat. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir dir;
    json trackId;

    explicit Fixture (double noteStart = 0.0)
    {
        call (dispatcher, "project.new");
        trackId = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id");
        pumpMessageLoop();
        call (dispatcher, "device.addInstrument", {{"trackId", trackId}});
        const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", 0}, {"length", 4}})
                              .at ("clip")
                              .at ("id");
        call (dispatcher, "notes.add",
              {{"clipId", clip}, {"notes", json::array ({{{"pitch", 60}, {"start", noteStart}, {"length", 1}}})}});
        pumpMessageLoop();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }
    juce::UndoManager& undo() { return dispatcher.context().project()->undoManager(); }
};

std::unique_ptr<juce::AudioFormatReader> readerFor (const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    return std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (file));
}

juce::AudioBuffer<float> readAll (const juce::File& file)
{
    const auto reader = readerFor (file);
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                     static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

float peakOf (const juce::AudioBuffer<float>& buffer)
{
    float peak = 0.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        peak = std::max (peak, buffer.getMagnitude (ch, 0, buffer.getNumSamples()));
    return peak;
}

double maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int samples)
{
    double maxDiff = 0.0;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < samples; ++i)
            maxDiff = std::max (maxDiff, std::abs (static_cast<double> (a.getSample (ch, i)) -
                                                   static_cast<double> (b.getSample (ch, i))));
    return maxDiff;
}

/** The fields of a WAV file's "fmt " chunk, parsed by hand (independent of JUCE's reader). */
struct WavHeader
{
    int formatTag = 0; ///< 1 = PCM, 3 = IEEE float (sub-format of WAVE_FORMAT_EXTENSIBLE resolved).
    int channels = 0;
    int sampleRate = 0;
    int bitsPerSample = 0;
    int blockAlign = 0;
    std::int64_t dataBytes = -1;
};

WavHeader headerOf (const juce::File& file)
{
    juce::MemoryBlock bytes;
    REQUIRE (file.loadFileAsData (bytes));
    const auto* data = static_cast<const unsigned char*> (bytes.getData());
    const auto size = bytes.getSize();
    REQUIRE (size >= 12);
    REQUIRE (std::memcmp (data, "RIFF", 4) == 0);
    REQUIRE (std::memcmp (data + 8, "WAVE", 4) == 0);
    const auto u16 = [&] (std::size_t at) { return static_cast<int> (data[at] | (data[at + 1] << 8)); };
    const auto u32 = [&] (std::size_t at)
    {
        return static_cast<std::int64_t> (static_cast<std::uint32_t> (u16 (at)) |
                                          (static_cast<std::uint32_t> (u16 (at + 2)) << 16));
    };

    WavHeader header;
    for (std::size_t pos = 12; pos + 8 <= size;)
    {
        const auto chunkSize = static_cast<std::size_t> (u32 (pos + 4));
        if (std::memcmp (data + pos, "fmt ", 4) == 0)
        {
            header.formatTag = u16 (pos + 8);
            header.channels = u16 (pos + 10);
            header.sampleRate = static_cast<int> (u32 (pos + 12));
            header.blockAlign = u16 (pos + 20);
            header.bitsPerSample = u16 (pos + 22);
            if (header.formatTag == 0xfffe) // WAVE_FORMAT_EXTENSIBLE: the sub-format GUID starts with the tag
                header.formatTag = u16 (pos + 8 + 24);
        }
        else if (std::memcmp (data + pos, "data", 4) == 0)
            header.dataBytes = static_cast<std::int64_t> (chunkSize);
        pos += 8 + chunkSize + (chunkSize & 1);
    }
    return header;
}

/** Names of all entries in a folder (hidden ones too). */
juce::StringArray entriesOf (const juce::File& folder)
{
    juce::StringArray names;
    for (const auto& entry : juce::RangedDirectoryIterator (folder, false, "*", juce::File::findFilesAndDirectories))
        names.add (entry.getFile().getFileName());
    names.sort (false);
    return names;
}

/** Writes a 32-bit float stereo WAV with `left`/`right` sample functions (encodeWav tests). */
template <typename Left, typename Right>
juce::File writeFloatWav (const juce::File& file, int frames, Left left, Right right)
{
    juce::AudioBuffer<float> buffer (2, frames);
    for (int i = 0; i < frames; ++i)
    {
        buffer.setSample (0, i, static_cast<float> (left (i)));
        buffer.setSample (1, i, static_cast<float> (right (i)));
    }
    juce::WavAudioFormat wav;
    auto stream = file.createOutputStream();
    REQUIRE (stream != nullptr);
    std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (stream.get(), 48000.0, 2, 32, {}, 0));
    REQUIRE (writer != nullptr);
    juce::ignoreUnused (stream.release());
    REQUIRE (writer->writeFromAudioSampleBuffer (buffer, 0, frames));
    return file;
}

constexpr double lsb24 = 1.0 / 8388608.0; // 2^-23
constexpr double lsb16 = 1.0 / 32768.0;   // 2^-15
} // namespace

TEST_CASE ("T-083 AC1 exported 24-bit WAV has the expected header and matches the offline render within 1 LSB",
           "[commands][export]")
{
    Fixture f;
    const auto file = f.dir.file ("song.wav");
    const auto result =
        call (f.dispatcher, "export.audio", {{"path", pathOf (file)}, {"format", "wav"}, {"bitDepth", "24"}});

    CHECK (result.at ("path").get<std::string>() == pathOf (file));
    CHECK (result.at ("format") == "wav");
    CHECK (result.at ("sampleRate") == 48000);
    CHECK (result.at ("bitDepth") == "24");
    CHECK (result.at ("channels") == 2);
    CHECK (result.at ("dither") == false);
    CHECK (result.at ("nonFiniteSamples") == 0);
    CHECK (juce::exactlyEqual (result.at ("gainDb").get<double>(), 0.0));
    const auto length = result.at ("lengthSamples").get<std::int64_t>();
    // Song = 0 .. the clip end (4 beats = 2 s = 96000 samples) plus the effect tail (the note ended at 0.5 s).
    CHECK (length == 96000 + std::llround (result.at ("tailSeconds").get<double>() * 48000.0));
    CHECK (length >= 96000);

    const auto header = headerOf (file);
    CHECK (header.formatTag == 1); // PCM
    CHECK (header.channels == 2);
    CHECK (header.sampleRate == 48000);
    CHECK (header.bitsPerSample == 24);
    CHECK (header.blockAlign == 6);
    CHECK (header.dataBytes == length * 6);

    // The offline render (32-bit float) of the same range.
    const auto referenceFile = f.dir.file ("reference.wav");
    const tracktion::TimeRange range (tracktion::TimePosition(),
                                      tracktion::TimePosition::fromSeconds (static_cast<double> (length) / 48000.0));
    const auto reference = vibe::renderToWav (f.edit(), range, referenceFile);
    REQUIRE (reference.ok);
    REQUIRE (reference.numSamples == length);

    const auto exported = readAll (file);
    const auto expected = readAll (referenceFile);
    REQUIRE (exported.getNumChannels() == 2);
    REQUIRE (exported.getNumSamples() == expected.getNumSamples());
    CHECK (peakOf (expected) > 0.01f);
    CHECK (maxDifference (exported, expected, exported.getNumSamples()) <= lsb24);
    CHECK (std::abs (result.at ("peakDb").get<double>() - 20.0 * std::log10 (static_cast<double> (peakOf (expected)))) <
           1.0e-4);

    // Written atomically: neither the hidden float render nor the hidden export temporary is left next to it.
    CHECK (entriesOf (f.dir.path()) == juce::StringArray ({"reference.wav", "song.wav"}));
}

TEST_CASE ("T-083 AC1 16-bit, 32-bit float and 44.1 kHz headers; 16-bit within 1 LSB, float identical",
           "[commands][export]")
{
    Fixture f;
    const auto referenceFile = f.dir.file ("reference.wav");
    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (1.0));

    SECTION ("16-bit at 44.1 kHz")
    {
        const auto file = f.dir.file ("a.wav");
        const auto result = call (f.dispatcher, "export.audio",
                                  {{"path", pathOf (file)},
                                   {"format", "wav"},
                                   {"bitDepth", "16"},
                                   {"sampleRate", 44100},
                                   {"start", 0},
                                   {"end", 2}});
        CHECK (result.at ("lengthSamples") == 44100);
        CHECK (result.at ("tailSeconds") == 0);
        const auto header = headerOf (file);
        CHECK (header.formatTag == 1);
        CHECK (header.channels == 2);
        CHECK (header.sampleRate == 44100);
        CHECK (header.bitsPerSample == 16);
        CHECK (header.dataBytes == 44100 * 4);

        vibe::RenderOptions options;
        options.sampleRate = 44100.0;
        REQUIRE (vibe::renderToWav (f.edit(), range, referenceFile, options).ok);
        CHECK (maxDifference (readAll (file), readAll (referenceFile), 44100) <= lsb16);
    }

    SECTION ("32-bit float, the default rate")
    {
        const auto file = f.dir.file ("a.wav");
        const auto result = call (f.dispatcher, "export.audio",
                                  {{"path", pathOf (file)},
                                   {"format", "wav"},
                                   {"bitDepth", "32f"},
                                   {"start", 0},
                                   {"end", 2},
                                   {"dither", true}});
        CHECK (result.at ("bitDepth") == "32f");
        CHECK (result.at ("dither") == false); // never dithered
        const auto header = headerOf (file);
        CHECK (header.formatTag == 3); // IEEE float
        CHECK (header.bitsPerSample == 32);
        CHECK (header.sampleRate == 48000);

        REQUIRE (vibe::renderToWav (f.edit(), range, referenceFile).ok);
        CHECK (juce::exactlyEqual (maxDifference (readAll (file), readAll (referenceFile), 48000), 0.0));
    }

    SECTION ("default bit depth is 24")
    {
        const auto file = f.dir.file ("a.wav");
        const auto result =
            call (f.dispatcher, "export.audio", {{"path", pathOf (file)}, {"format", "wav"}, {"start", 0}, {"end", 2}});
        CHECK (result.at ("bitDepth") == "24");
        CHECK (headerOf (file).bitsPerSample == 24);
    }
}

TEST_CASE ("T-083 song range = 0 to the last clip end plus the effect tail", "[commands][export]")
{
    // Note at beat 3..4 into a 1000 ms delay without feedback: the echo rings until ~3 s, 1 s past the clip end.
    Fixture f (3.0);
    const auto device = call (f.dispatcher, "device.addEffect", {{"trackId", f.trackId}, {"pluginId", "delay"}})
                            .at ("device")
                            .at ("id");
    call (f.dispatcher, "device.setParameter", {{"deviceId", device}, {"parameterId", "time"}, {"value", 1000}});
    call (f.dispatcher, "device.setParameter", {{"deviceId", device}, {"parameterId", "feedback"}, {"value", 0}});
    call (f.dispatcher, "device.setParameter", {{"deviceId", device}, {"parameterId", "mix"}, {"value", 50}});
    pumpMessageLoop();

    const auto file = f.dir.file ("song.wav");
    const auto result =
        call (f.dispatcher, "export.audio", {{"path", pathOf (file)}, {"format", "wav"}, {"bitDepth", "32f"}});
    const auto tail = result.at ("tailSeconds").get<double>();
    const auto length = result.at ("lengthSamples").get<std::int64_t>();
    CHECK (tail > 0.9);
    CHECK (tail < vibe::exportMaxTailSeconds);
    CHECK (length == 96000 + std::llround (tail * 48000.0));

    // The file ends right after the last sample at or above -90 dBFS: a longer render is below it from there on.
    const auto threshold = static_cast<float> (juce::Decibels::decibelsToGain (vibe::exportTailThresholdDb));
    const auto exported = readAll (file);
    const auto last = exported.getNumSamples() - 1;
    CHECK (std::max (std::abs (exported.getSample (0, last)), std::abs (exported.getSample (1, last))) >= threshold);

    const auto longer = f.dir.file ("longer.wav");
    REQUIRE (vibe::renderToWav (f.edit(),
                                {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (2.0 + 10.0)}, longer)
                 .ok);
    const auto reference = readAll (longer);
    CHECK (juce::exactlyEqual (maxDifference (exported, reference, exported.getNumSamples()), 0.0));
    float after = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        after = std::max (after, reference.getMagnitude (ch, exported.getNumSamples(),
                                                         reference.getNumSamples() - exported.getNumSamples()));
    CHECK (after < threshold);

    // Loop and custom ranges never add a tail.
    call (f.dispatcher, "transport.setLoop", {{"start", 0}, {"length", 4}});
    const auto loop = call (f.dispatcher, "export.audio",
                            {{"path", pathOf (f.dir.file ("loop.wav"))}, {"format", "wav"}, {"range", "loop"}});
    CHECK (loop.at ("lengthSamples") == 96000);
    CHECK (loop.at ("tailSeconds") == 0);
}

TEST_CASE ("T-083 AC2 range loop exports exactly the loop length", "[commands][export]")
{
    Fixture f;
    // Loop 2..8 beats = 3 s at 120 BPM = 144000 samples at 48 kHz (132300 at 44.1 kHz); looping need not be on.
    call (f.dispatcher, "transport.setLoop", {{"start", 2}, {"length", 6}});
    pumpMessageLoop();

    const auto file = f.dir.file ("loop.wav");
    const auto result =
        call (f.dispatcher, "export.audio", {{"path", pathOf (file)}, {"format", "wav"}, {"range", "loop"}});
    CHECK (std::llabs (result.at ("lengthSamples").get<std::int64_t>() - 144000) <= 1);
    CHECK (result.at ("tailSeconds") == 0);
    auto reader = readerFor (file);
    REQUIRE (reader != nullptr);
    CHECK (std::llabs (reader->lengthInSamples - 144000) <= 1);

    const auto at44 = call (f.dispatcher, "export.audio",
                            {{"path", pathOf (file)},
                             {"format", "wav"},
                             {"range", "loop"},
                             {"sampleRate", 44100},
                             {"bitDepth", "16"},
                             {"normalize", true},
                             {"dither", true}});
    CHECK (std::llabs (at44.at ("lengthSamples").get<std::int64_t>() - 132300) <= 1);
    reader = readerFor (file);
    REQUIRE (reader != nullptr);
    CHECK (std::llabs (reader->lengthInSamples - 132300) <= 1);
}

TEST_CASE ("T-083 AC3 normalize produces a sample peak of -0.1 dBFS", "[commands][export]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto checkPeak = [&] (const json& extra, const juce::File& file)
    {
        json params{{"path", pathOf (file)}, {"format", "wav"}, {"normalize", true}};
        params.update (extra);
        const auto result = call (d, "export.audio", params);
        const auto peakDb = 20.0 * std::log10 (static_cast<double> (peakOf (readAll (file))));
        INFO (params.dump() << " -> file peak " << peakDb << " dBFS, result " << result.dump());
        CHECK (std::abs (peakDb - (-0.1)) <= 0.05);
        CHECK (std::abs (result.at ("peakDb").get<double>() - (-0.1)) <= 1.0e-6);
        return result.at ("gainDb").get<double>();
    };

    // The quiet synth is raised ...
    const auto raise = checkPeak ({{"bitDepth", "24"}}, f.dir.file ("n24.wav"));
    CHECK (raise > 0.0);
    CHECK (checkPeak ({{"bitDepth", "16"}, {"dither", true}}, f.dir.file ("n16.wav")) > 0.0);
    CHECK (checkPeak ({{"bitDepth", "32f"}, {"start", 0}, {"end", 2}}, f.dir.file ("n32.wav")) > 0.0);

    // ... and the gain always follows the un-normalized peak: peak + gain = -0.1 dBFS, also for a louder mix.
    call (d, "mixer.setVolume", {{"trackId", f.trackId}, {"volumeDb", 6}});
    pumpMessageLoop();
    const auto plain = call (d, "export.audio",
                             {{"path", pathOf (f.dir.file ("loud32.wav"))}, {"format", "wav"}, {"bitDepth", "32f"}});
    const auto loudGain = checkPeak ({{"bitDepth", "24"}}, f.dir.file ("loud24.wav"));
    CHECK (std::abs (plain.at ("peakDb").get<double>() + loudGain - (-0.1)) <= 1.0e-6);

    // Silence stays silent (no gain).
    const auto silent = call (d, "export.audio",
                              {{"path", pathOf (f.dir.file ("silent.wav"))},
                               {"format", "wav"},
                               {"normalize", true},
                               {"start", 8},
                               {"end", 12}});
    CHECK (juce::exactlyEqual (silent.at ("gainDb").get<double>(), 0.0));
    CHECK (juce::exactlyEqual (silent.at ("peakDb").get<double>(), -200.0));
    CHECK (juce::exactlyEqual (peakOf (readAll (f.dir.file ("silent.wav"))), 0.0f));
}

TEST_CASE ("T-083 TPDF dither: reproducible, at most 1.5 LSB from the float render, zero mean", "[commands][export]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const json base{{"format", "wav"}, {"bitDepth", "16"}, {"start", 0}, {"end", 2}};
    const auto exportTo = [&] (const std::string& name, bool dither)
    {
        auto params = base;
        params["path"] = pathOf (f.dir.file (name));
        params["dither"] = dither;
        return call (d, "export.audio", params);
    };

    CHECK (exportTo ("d1.wav", true).at ("dither") == true);
    CHECK (exportTo ("d2.wav", true).at ("dither") == true);
    CHECK (exportTo ("plain.wav", false).at ("dither") == false);
    CHECK (f.dir.file ("d1.wav").hasIdenticalContentTo (f.dir.file ("d2.wav")));
    CHECK_FALSE (f.dir.file ("d1.wav").hasIdenticalContentTo (f.dir.file ("plain.wav")));

    const auto referenceFile = f.dir.file ("reference.wav");
    REQUIRE (vibe::renderToWav (f.edit(), {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (1.0)},
                                referenceFile)
                 .ok);
    const auto dithered = readAll (f.dir.file ("d1.wav"));
    const auto reference = readAll (referenceFile);
    CHECK (maxDifference (dithered, reference, 48000) <= 1.5 * lsb16);

    // On the silent part (after the note's release) the error is the dither noise alone: mean ~0, not all zero,
    // within +-1 LSB.
    double sum = 0.0;
    int nonZero = 0;
    for (int i = 36000; i < 48000; ++i)
    {
        REQUIRE (juce::exactlyEqual (reference.getSample (0, i), 0.0f));
        const auto error = static_cast<double> (dithered.getSample (0, i)) / lsb16;
        CHECK (std::abs (error) <= 1.0);
        sum += error;
        nonZero += juce::exactlyEqual (error, 0.0) ? 0 : 1;
    }
    CHECK (std::abs (sum / 12000.0) < 0.05);
    CHECK (nonZero > 1000);
}

TEST_CASE ("T-083 AC4 an invalid path or an existing folder returns a structured error and writes nothing",
           "[commands][export]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto existingFolder = f.dir.file ("existing.wav");
    REQUIRE (existingFolder.createDirectory().wasOk());
    const auto entriesBefore = entriesOf (f.dir.path());

    SECTION ("existing folder")
    {
        const auto result = callExpectingError (
            d, "export.audio", {{"path", pathOf (existingFolder)}, {"format", "wav"}}, ErrorCode::invalidParams);
        CHECK (errorPath (result) == "params.path");
        CHECK (result.error().message.find ("existing folder") != std::string::npos);
        CHECK (existingFolder.isDirectory());
    }

    SECTION ("relative paths")
    {
        for (const auto* relative : {"mix.wav", "exports/mix.wav", "./mix.wav", "~/mix.wav", ""})
        {
            const auto result = callExpectingError (d, "export.audio", {{"path", relative}, {"format", "wav"}},
                                                    ErrorCode::invalidParams);
            CHECK (errorPath (result) == "params.path");
        }
        CHECK_FALSE (juce::File::getCurrentWorkingDirectory().getChildFile ("mix.wav").exists());
    }

    SECTION ("path in a missing folder")
    {
        const auto missing = f.dir.file ("missing");
        const auto result = callExpectingError (
            d, "export.audio", {{"path", pathOf (missing.getChildFile ("mix.wav"))}, {"format", "wav"}},
            ErrorCode::ioError);
        CHECK (errorPath (result) == pathOf (missing));
        CHECK_FALSE (missing.exists());
    }

    SECTION ("extension does not match the format")
    {
        for (const auto* name : {"mix.mp3", "mix", ".wav"})
        {
            const auto result = callExpectingError (
                d, "export.audio", {{"path", pathOf (f.dir.file (name))}, {"format", "wav"}}, ErrorCode::invalidParams);
            CHECK (errorPath (result) == "params.path");
            CHECK (result.error().message.find (".wav") != std::string::npos);
        }
    }

    SECTION ("other invalid params")
    {
        const auto path = pathOf (f.dir.file ("mix.wav"));
        const auto expectInvalid = [&] (const json& params, const std::string& where)
        {
            auto withPath = params;
            withPath["path"] = path;
            const auto result = callExpectingError (d, "export.audio", withPath, ErrorCode::invalidParams);
            CHECK (errorPath (result) == where);
        };
        expectInvalid ({{"format", "flac"}}, "params.format");
        expectInvalid ({{"format", "mp3"}}, "params.path"); // T-084: mp3 exists, but needs a .mp3 path
        expectInvalid (json::object(), "params");           // missing required format
        expectInvalid ({{"format", "wav"}, {"bitDepth", "8"}}, "params.bitDepth");
        expectInvalid ({{"format", "wav"}, {"bitDepth", 24}}, "params.bitDepth");
        expectInvalid ({{"format", "wav"}, {"sampleRate", 44800}}, "params.sampleRate");
        expectInvalid ({{"format", "wav"}, {"start", 0}}, "params.end");
        expectInvalid ({{"format", "wav"}, {"start", 4}, {"end", 2}}, "params.end");
        expectInvalid ({{"format", "wav"}, {"start", 0}, {"end", 4}, {"range", "loop"}}, "params.range");
        expectInvalid ({{"format", "wav"}, {"normalize", "yes"}}, "params.normalize");
        call (d, "project.new");
        expectInvalid ({{"format", "wav"}}, "params.range"); // empty song
    }

    CHECK (entriesOf (f.dir.path()) == entriesBefore);
}

TEST_CASE ("T-083 export.audio replaces an existing file and leaves the project and undo history unchanged",
           "[commands][export][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto* info = vibe::schema::findCommand ("export.audio");
    REQUIRE (info != nullptr);
    CHECK_FALSE (info->undoable);
    CHECK (info->mutates);
    CHECK (info->mcp);
    CHECK (d.isMutating ("export.audio"));

    const auto file = f.dir.file ("mix.wav");
    REQUIRE (file.replaceWithText ("not a wav"));
    const auto before = call (d, "project.get");
    const auto undoBefore = f.undo().getUndoDescriptions();

    call (d, "transport.play");
    pumpMessageLoop();
    call (d, "export.audio", {{"path", pathOf (file)}, {"format", "wav"}, {"start", 0}, {"end", 1}});
    pumpMessageLoop (100);
    CHECK (call (d, "transport.get").at ("playing").get<bool>()); // T-213: playback goes on

    const auto reader = readerFor (file);
    REQUIRE (reader != nullptr);
    CHECK (reader->lengthInSamples == 24000);
    CHECK (entriesOf (f.dir.path()) == juce::StringArray ("mix.wav"));

    auto after = call (d, "project.get");
    CHECK (after == before);
    CHECK (f.undo().getUndoDescriptions() == undoBefore);
}

TEST_CASE ("T-083 export.audio needs an open project", "[commands][export]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir dir;
    callExpectingError (dispatcher, "export.audio", {{"path", pathOf (dir.file ("x.wav"))}, {"format", "wav"}},
                        ErrorCode::noProject);
    CHECK_FALSE (dir.file ("x.wav").exists());
}

TEST_CASE ("T-083 encodeWav: rounding, clipping, tail trim and normalize on a synthetic signal", "[export]")
{
    vibe::test::TempDir dir;
    // 1000 frames: left 0.25 (frames < 600), then a tail at -80 dBFS until frame 800, then -100 dBFS; right silent
    // except one sample of 1.5 (above full scale) at frame 10.
    const auto tailLevel = juce::Decibels::decibelsToGain (-80.0);
    const auto quietLevel = juce::Decibels::decibelsToGain (-100.0, -1000.0);
    const auto source = writeFloatWav (
        dir.file ("source.wav"), 1000, [&] (int i) { return i < 600   ? 0.25
                                                            : i < 800 ? tailLevel
                                                                      : quietLevel; },
        [] (int i) { return i == 10 ? 1.5 : 0.0; });

    SECTION ("whole file, 24-bit: clipped above full scale, rounded elsewhere")
    {
        const auto out = dir.file ("out.wav");
        vibe::WavEncodeOptions options;
        const auto result = vibe::encodeWav (source, out, options);
        REQUIRE (result.ok);
        CHECK (result.numSamples == 1000);
        CHECK (result.tailSamples == 0);
        CHECK (std::abs (result.peakDb - 20.0 * std::log10 (1.5)) < 1.0e-6);
        const auto read = readAll (out);
        CHECK (juce::exactlyEqual (read.getSample (1, 10), static_cast<float> (1.0 - lsb24)));
        CHECK (juce::exactlyEqual (read.getSample (0, 0), 0.25f));
        CHECK (std::abs (read.getSample (0, 700) - tailLevel) <= 0.5 * lsb24);
    }

    SECTION ("tail trimmed after the last sample at or above -90 dBFS")
    {
        const auto out = dir.file ("out.wav");
        vibe::WavEncodeOptions options;
        options.bitDepth = 32;
        options.tailStartSample = 500;
        const auto result = vibe::encodeWav (source, out, options);
        REQUIRE (result.ok);
        CHECK (result.numSamples == 800);
        CHECK (result.tailSamples == 300);
        CHECK (readerFor (out)->lengthInSamples == 800);

        // The threshold applies after normalize: raising a quiet source by ~60 dB lifts its -100 dBFS tail to
        // ~-40 dBFS, so the whole tail is kept.
        const auto quiet = writeFloatWav (
            dir.file ("quiet.wav"), 1000, [&] (int i) { return i < 600 ? 0.001 : quietLevel; },
            [] (int) { return 0.0; });
        options.normalize = true;
        const auto raised = vibe::encodeWav (quiet, out, options);
        REQUIRE (raised.ok);
        CHECK (raised.numSamples == 1000);
        CHECK (std::abs (raised.gainDb - (-0.1 - 20.0 * std::log10 (0.001))) < 1.0e-4);
        CHECK (std::abs (20.0 * std::log10 (static_cast<double> (peakOf (readAll (out)))) - (-0.1)) < 1.0e-4);
    }

    SECTION ("a silent tail adds nothing")
    {
        const auto silentTail = writeFloatWav (
            dir.file ("silent.wav"), 1000, [] (int i) { return i < 600 ? 0.5 : 0.0; }, [] (int) { return 0.0; });
        vibe::WavEncodeOptions options;
        options.tailStartSample = 700;
        const auto result = vibe::encodeWav (silentTail, dir.file ("out.wav"), options);
        REQUIRE (result.ok);
        CHECK (result.numSamples == 700);
        CHECK (result.tailSamples == 0);
    }

    SECTION ("bad input")
    {
        vibe::WavEncodeOptions options;
        options.bitDepth = 20;
        CHECK_FALSE (vibe::encodeWav (source, dir.file ("out.wav"), options).ok);
        CHECK_FALSE (vibe::encodeWav (dir.file ("missing.wav"), dir.file ("out.wav"), {}).ok);
    }
}

TEST_CASE ("T-083 encodeWav: NaN and infinite source samples are written as 0, counted, and ignored for normalize "
           "and the tail",
           "[export]")
{
    vibe::test::TempDir dir;
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    // Left: 0.5 for frames < 600 except NaN at 100 and +inf at 200, then silence with -inf at 900 (in the tail);
    // right: 0.25 for frames < 600 except NaN at 300.
    const auto source = writeFloatWav (
        dir.file ("broken.wav"), 1000,
        [&] (int i) {
            return i == 100 ? nan : i == 200 ? inf : i == 900 ? -inf : i < 600 ? 0.5 : 0.0;
        },
        [&] (int i) { return i == 300  ? nan
                             : i < 600 ? 0.25
                                       : 0.0; });
    {
        const auto written = readAll (source);
        REQUIRE (std::isnan (written.getSample (0, 100)));
        REQUIRE (std::isinf (written.getSample (0, 200)));
        REQUIRE (std::isinf (written.getSample (0, 900)));
    }

    SECTION ("every bit depth, with and without normalize and dither")
    {
        for (const int bits : {16, 24, 32})
            for (const bool normalize : {false, true})
                for (const bool dither : {false, true})
                {
                    INFO ("bits " << bits << " normalize " << normalize << " dither " << dither);
                    const auto out = dir.file ("out.wav");
                    vibe::WavEncodeOptions options;
                    options.bitDepth = bits;
                    options.normalize = normalize;
                    options.dither = dither;
                    const auto result = vibe::encodeWav (source, out, options);
                    REQUIRE (result.ok);
                    CHECK (result.nonFiniteSamples == 4);
                    CHECK (std::isfinite (result.gainDb));
                    CHECK (std::isfinite (result.peakDb));
                    // The finite peak (0.5) sets the gain, not the infinite sample.
                    const auto expectedGainDb = normalize ? -0.1 - 20.0 * std::log10 (0.5) : 0.0;
                    CHECK (std::abs (result.gainDb - expectedGainDb) < 1.0e-6);
                    CHECK (std::abs (result.peakDb - (normalize ? -0.1 : 20.0 * std::log10 (0.5))) < 1.0e-6);

                    const auto read = readAll (out);
                    REQUIRE (read.getNumSamples() == 1000);
                    const auto lsb = bits == 16 ? lsb16 : lsb24;
                    const auto tolerance = bits == 32 ? 0.0 : dither ? 1.5 * lsb : 0.0;
                    for (const auto& [ch, frame] : {std::pair{0, 100}, {0, 200}, {0, 900}, {1, 300}})
                    {
                        INFO ("channel " << ch << " frame " << frame);
                        CHECK (std::abs (static_cast<double> (read.getSample (ch, frame))) <= tolerance);
                    }
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < 1000; ++i)
                            REQUIRE (std::isfinite (read.getSample (ch, i)));
                }
    }

    SECTION ("an infinite sample in the tail does not extend it")
    {
        vibe::WavEncodeOptions options;
        options.tailStartSample = 500;
        const auto result = vibe::encodeWav (source, dir.file ("tail.wav"), options);
        REQUIRE (result.ok);
        CHECK (result.numSamples == 600); // the last finite sample >= -90 dBFS is frame 599; -inf at 900 is ignored
        CHECK (result.tailSamples == 100);
        CHECK (result.nonFiniteSamples == 3); // frame 900 lies past the cut
    }

    SECTION ("a source with only non-finite samples is exported as silence")
    {
        const auto allNan =
            writeFloatWav (dir.file ("nan.wav"), 64, [&] (int) { return nan; }, [&] (int) { return inf; });
        vibe::WavEncodeOptions options;
        options.normalize = true;
        const auto result = vibe::encodeWav (allNan, dir.file ("silence.wav"), options);
        REQUIRE (result.ok);
        CHECK (result.nonFiniteSamples == 128);
        CHECK (juce::exactlyEqual (result.gainDb, 0.0));
        CHECK (juce::exactlyEqual (result.peakDb, vibe::exportSilenceDb));
        CHECK (juce::exactlyEqual (peakOf (readAll (dir.file ("silence.wav"))), 0.0f));
    }
}
