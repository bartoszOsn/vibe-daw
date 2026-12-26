// T-089: project.render (offline render of the master to a 32-bit float stereo WAV).
// AC1 (RPC against vibe-engine --headless) is tests/rpc/test_render.py; the in-process counterpart is here.
// AC2: sample counts of custom and loop ranges. AC3: path errors write nothing. AC4: project.get and the undo
// history are unchanged.

#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <string>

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

/** A project with one MIDI track playing the built-in synth: one clip at 0..4 beats with C4 for 1 beat. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir dir;

    Fixture()
    {
        call (dispatcher, "project.new");
        const auto track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id");
        pumpMessageLoop();
        call (dispatcher, "device.addInstrument", {{"trackId", track}});
        const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 4}})
                              .at ("clip")
                              .at ("id");
        call (dispatcher, "notes.add",
              {{"clipId", clip}, {"notes", json::array ({{{"pitch", 60}, {"start", 0}, {"length", 1}}})}});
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

/** Names of all entries in a folder (hidden ones too). */
juce::StringArray entriesOf (const juce::File& folder)
{
    juce::StringArray names;
    for (const auto& entry : juce::RangedDirectoryIterator (folder, false, "*", juce::File::findFilesAndDirectories))
        names.add (entry.getFile().getFileName());
    names.sort (false);
    return names;
}
} // namespace

TEST_CASE ("T-089 project.render writes a 32-bit float stereo WAV and reports its length, rate and peak",
           "[commands][render]")
{
    Fixture f;
    const auto file = f.dir.file ("song.wav");
    const auto result = call (f.dispatcher, "project.render", {{"path", pathOf (file)}});

    CHECK (result.at ("path").get<std::string>() == pathOf (file));
    // Default range = song (0 .. end of the last clip = 4 beats = 2 s at 120 BPM), default rate 48 kHz.
    CHECK (result.at ("sampleRate").get<int>() == 48000);
    CHECK (result.at ("lengthSamples").get<std::int64_t>() == 96000);

    const auto reader = readerFor (file);
    REQUIRE (reader != nullptr);
    CHECK (reader->numChannels == 2);
    CHECK (reader->bitsPerSample == 32);
    CHECK (reader->usesFloatingPointData);
    CHECK (juce::exactlyEqual (reader->sampleRate, 48000.0));
    CHECK (reader->lengthInSamples == 96000);

    const auto samples = readAll (file);
    const auto peak = std::max (samples.getMagnitude (0, 0, samples.getNumSamples()),
                                samples.getMagnitude (1, 0, samples.getNumSamples()));
    REQUIRE (peak > 0.0f);
    CHECK (std::abs (result.at ("peakDb").get<double>() - 20.0 * std::log10 (static_cast<double> (peak))) < 1.0e-6);

    // Written atomically: no temporary file is left next to it.
    CHECK (entriesOf (f.dir.path()) == juce::StringArray ("song.wav"));
}

TEST_CASE ("T-089 project.render matches vibe::renderToWav of the same edit", "[commands][render]")
{
    Fixture f;
    const auto commandFile = f.dir.file ("command.wav");
    const auto referenceFile = f.dir.file ("reference.wav");
    call (f.dispatcher, "project.render", {{"path", pathOf (commandFile)}, {"start", 0}, {"end", 6}});

    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (3.0));
    const auto reference = vibe::renderToWav (f.edit(), range, referenceFile);
    REQUIRE (reference.ok);

    const auto a = readAll (commandFile);
    const auto b = readAll (referenceFile);
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float maxDiff = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            maxDiff = std::max (maxDiff, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    CHECK (maxDiff <= 1.0e-6f);
    CHECK (a.getMagnitude (0, a.getNumSamples()) > 0.01f);
}

TEST_CASE ("T-089 AC2 range {start: 0, end: 4} at 120 BPM / 48 kHz yields 96000 samples", "[commands][render]")
{
    Fixture f;
    // An empty project renders a custom range too (silence).
    call (f.dispatcher, "project.new");
    CHECK (juce::exactlyEqual (call (f.dispatcher, "transport.get").at ("tempoBpm").get<double>(), 120.0));

    const auto file = f.dir.file ("range.wav");
    const auto result = call (f.dispatcher, "project.render",
                              {{"path", pathOf (file)}, {"start", 0}, {"end", 4}, {"sampleRate", 48000}});
    CHECK (std::llabs (result.at ("lengthSamples").get<std::int64_t>() - 96000) <= 1);
    CHECK (juce::exactlyEqual (result.at ("peakDb").get<double>(), -200.0)); // silence

    const auto reader = readerFor (file);
    REQUIRE (reader != nullptr);
    CHECK (std::llabs (reader->lengthInSamples - 96000) <= 1);

    // 44.1 kHz: 2 s = 88200 samples.
    const auto rate44 =
        call (f.dispatcher, "project.render",
              {{"path", pathOf (f.dir.file ("range44.wav"))}, {"start", 0}, {"end", 4}, {"sampleRate", 44100}});
    CHECK (rate44.at ("sampleRate").get<int>() == 44100);
    CHECK (std::llabs (rate44.at ("lengthSamples").get<std::int64_t>() - 88200) <= 1);
}

TEST_CASE ("T-089 AC2 range loop yields the loop length", "[commands][render]")
{
    Fixture f;
    // Loop 2..8 beats = 3 s at 120 BPM = 144000 samples at 48 kHz; looping need not be enabled.
    call (f.dispatcher, "transport.setLoop", {{"start", 2}, {"length", 6}});
    pumpMessageLoop();

    const auto file = f.dir.file ("loop.wav");
    const auto result = call (f.dispatcher, "project.render", {{"path", pathOf (file)}, {"range", "loop"}});
    CHECK (std::llabs (result.at ("lengthSamples").get<std::int64_t>() - 144000) <= 1);

    const auto reader = readerFor (file);
    REQUIRE (reader != nullptr);
    CHECK (std::llabs (reader->lengthInSamples - 144000) <= 1);

    // A different tempo changes the length in samples, not in beats: 6 beats at 90 BPM = 4 s.
    call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 90}});
    pumpMessageLoop();
    const auto slower = call (f.dispatcher, "project.render", {{"path", pathOf (file)}, {"range", "loop"}});
    CHECK (std::llabs (slower.at ("lengthSamples").get<std::int64_t>() - 192000) <= 1);
}

TEST_CASE ("T-089 AC3 invalid render paths return structured errors and write nothing", "[commands][render]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto existingFolder = f.dir.file ("existing.wav");
    REQUIRE (existingFolder.createDirectory().wasOk());
    const auto entriesBefore = entriesOf (f.dir.path());

    SECTION ("relative path")
    {
        for (const auto* relative : {"mix.wav", "renders/mix.wav", "./mix.wav", "~/mix.wav"})
        {
            const auto result =
                callExpectingError (d, "project.render", {{"path", relative}}, ErrorCode::invalidParams);
            CHECK (errorPath (result) == "params.path");
            // The message names a file path, not a project path (review finding #4).
            CHECK (result.error().message.find ("must be an absolute file path") != std::string::npos);
            CHECK (result.error().message.find ("Project path") == std::string::npos);
        }
        CHECK_FALSE (juce::File::getCurrentWorkingDirectory().getChildFile ("mix.wav").exists());
    }

    SECTION ("path in a missing folder")
    {
        const auto missing = f.dir.file ("missing");
        const auto result = callExpectingError (
            d, "project.render", {{"path", pathOf (missing.getChildFile ("mix.wav"))}}, ErrorCode::ioError);
        CHECK (errorPath (result) == pathOf (missing));
        CHECK_FALSE (missing.exists());
    }

    SECTION ("existing folder")
    {
        const auto result =
            callExpectingError (d, "project.render", {{"path", pathOf (existingFolder)}}, ErrorCode::invalidParams);
        CHECK (errorPath (result) == "params.path");
        CHECK (existingFolder.isDirectory());
    }

    SECTION ("not a .wav file")
    {
        const auto result = callExpectingError (d, "project.render", {{"path", pathOf (f.dir.file ("mix.mp3"))}},
                                                ErrorCode::invalidParams);
        CHECK (errorPath (result) == "params.path");
    }

    CHECK (entriesOf (f.dir.path()) == entriesBefore);
}

TEST_CASE ("T-089 project.render rejects invalid ranges, rates and empty songs and writes nothing",
           "[commands][render]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto file = f.dir.file ("mix.wav");
    const auto path = pathOf (file);

    const auto expectInvalid = [&] (const json& params, const std::string& where)
    {
        auto withPath = params;
        withPath["path"] = path;
        const auto result = callExpectingError (d, "project.render", withPath, ErrorCode::invalidParams);
        CHECK (errorPath (result) == where);
    };

    expectInvalid ({{"start", 0}}, "params.end");
    expectInvalid ({{"end", 4}}, "params.start");
    expectInvalid ({{"start", 4}, {"end", 4}}, "params.end");
    expectInvalid ({{"start", 4}, {"end", 2}}, "params.end");
    expectInvalid ({{"start", 0}, {"end", 4}, {"range", "song"}}, "params.range");
    expectInvalid ({{"start", 0}, {"end", 1.0e12}}, "params.end");
    expectInvalid ({{"range", "all"}}, "params.range");
    expectInvalid ({{"sampleRate", 44800}}, "params.sampleRate");
    expectInvalid ({{"sampleRate", 96000}}, "params.sampleRate");

    // An empty project has no song to render.
    call (d, "project.new");
    expectInvalid (json::object(), "params.range");
    expectInvalid ({{"range", "song"}}, "params.range");

    CHECK_FALSE (file.exists());
    CHECK (entriesOf (f.dir.path()).isEmpty());
}

TEST_CASE ("T-089 project.render rejects a range shorter than one sample and writes nothing", "[commands][render]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto file = f.dir.file ("x.wav");

    // At 120 BPM one beat is 0.5 s: 1e-6 beats = 0.024 samples, 1e-5 beats = 0.24 samples at 48 kHz (both round
    // to 0); the second also at 44.1 kHz.
    for (const auto& params :
         {json{{"start", 0}, {"end", 1.0e-6}}, json{{"start", 0}, {"end", 1.0e-5}},
          json{{"start", 0}, {"end", 1.0e-5}, {"sampleRate", 44100}}, json{{"start", 2}, {"end", 2.00001}}})
    {
        auto withPath = params;
        withPath["path"] = pathOf (file);
        const auto result = callExpectingError (d, "project.render", withPath, ErrorCode::invalidParams);
        CHECK (errorPath (result) == "params.end");
        CHECK (result.error().message.find ("shorter than one sample") != std::string::npos);
    }

    // The sample rate is validated before the range.
    const auto badRate = callExpectingError (
        d, "project.render", {{"path", pathOf (file)}, {"start", 0}, {"end", 1.0e-6}, {"sampleRate", 96000}},
        ErrorCode::invalidParams);
    CHECK (errorPath (badRate) == "params.sampleRate");

    CHECK_FALSE (file.exists());
    CHECK (entriesOf (f.dir.path()).isEmpty());

    // One sample is enough: 1 / 48000 s = 1 / 24000 beats at 120 BPM.
    const auto oneSample = call (d, "project.render", {{"path", pathOf (file)}, {"start", 0}, {"end", 1.0 / 24000.0}});
    CHECK (oneSample.at ("lengthSamples") == 1);
    CHECK (file.existsAsFile());
}

TEST_CASE ("T-089 project.render replaces an existing file", "[commands][render]")
{
    Fixture f;
    const auto file = f.dir.file ("mix.wav");
    REQUIRE (file.replaceWithText ("not a wav"));

    const auto result = call (f.dispatcher, "project.render", {{"path", pathOf (file)}, {"start", 0}, {"end", 1}});
    CHECK (result.at ("lengthSamples").get<std::int64_t>() == 24000);
    const auto reader = readerFor (file);
    REQUIRE (reader != nullptr);
    CHECK (reader->lengthInSamples == 24000);
    CHECK (entriesOf (f.dir.path()) == juce::StringArray ("mix.wav"));
}

TEST_CASE ("T-089 AC4 project.render leaves project.get and the undo history unchanged", "[commands][render][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    call (d, "transport.setLoop", {{"start", 0}, {"length", 4}});
    pumpMessageLoop();

    CHECK (d.isMutating ("project.render"));
    const auto* info = vibe::schema::findCommand ("project.render");
    REQUIRE (info != nullptr);
    CHECK_FALSE (info->undoable);
    CHECK (info->mutates);
    CHECK (info->mcp);

    const auto before = call (d, "project.get");
    const auto undoBefore = f.undo().getUndoDescriptions();
    const auto redoBefore = f.undo().getRedoDescriptions();

    call (d, "project.render", {{"path", pathOf (f.dir.file ("song.wav"))}});
    pumpMessageLoop();
    call (d, "project.render", {{"path", pathOf (f.dir.file ("loop.wav"))}, {"range", "loop"}});
    pumpMessageLoop();
    callExpectingError (d, "project.render", {{"path", "relative.wav"}}, ErrorCode::invalidParams);
    pumpMessageLoop();

    CHECK (call (d, "project.get") == before);
    CHECK (f.undo().getUndoDescriptions() == undoBefore);
    CHECK (f.undo().getRedoDescriptions() == redoBefore);

    // edit.undo still reverts the last undoable command (the loop change), not the render.
    call (d, "edit.undo");
    pumpMessageLoop();
    CHECK (juce::exactlyEqual (call (d, "project.get").at ("loop").at ("length").get<double>(), 16.0));
}

TEST_CASE ("T-089, T-213 AC1 playback goes on during and after project.render", "[commands][render]")
{
    Fixture f;
    auto& d = f.dispatcher;
    call (d, "transport.play");
    pumpMessageLoop();

    call (d, "project.render", {{"path", pathOf (f.dir.file ("song.wav"))}});
    pumpMessageLoop (100);
    CHECK (call (d, "transport.get").at ("playing").get<bool>());
    CHECK (d.context().project()->playback().isPlayRequested());
}

TEST_CASE ("T-089 project.render needs an open project", "[commands][render]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir dir;
    callExpectingError (dispatcher, "project.render", {{"path", pathOf (dir.file ("x.wav"))}}, ErrorCode::noProject);
    CHECK_FALSE (dir.file ("x.wav").exists());
}
