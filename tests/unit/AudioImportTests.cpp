// T-021: clip.importAudio and the project's content-addressed audio store.
// AC1: importing a 1 s 440 Hz WAV at beat 4 creates a 2-beat clip (120 BPM); the offline render matches a golden.
// AC2: importing the same file twice stores one file in audio/; missing/unsupported files fail and change nothing.
// AC3: save as to a new folder, then open from it after deleting the source file, renders identically (golden).
// AC4: the import is undoable.
// The WAV fixtures are generated in temporary folders (support/AudioFixtures.h).

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/versioning/VersionDiff.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_cryptography/juce_cryptography.h>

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

std::string createTrack (CommandDispatcher& dispatcher, const std::string& kind, const std::string& name)
{
    return call (dispatcher, "track.create", {{"kind", kind}, {"name", name}})
        .at ("track")
        .at ("id")
        .get<std::string>();
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** Store files (audio/<sha256>.<ext>) below `root`. */
juce::Array<juce::File> storeFiles (const juce::File& root)
{
    return root.getChildFile ("audio").findChildFiles (juce::File::findFiles, false, "*");
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string audio;
    std::string midi;
    juce::File sine; // 1 s 440 Hz, 48 kHz mono 16-bit

    Fixture()
    {
        call (dispatcher, "project.new");
        audio = createTrack (dispatcher, "audio", "Vox");
        midi = createTrack (dispatcher, "midi", "Keys");
        sine = testEngine.tempDir().file ("sine 440.wav");
        REQUIRE (vibe::test::writeSineWav (sine));
        pumpMessageLoop();
    }

    vibe::model::Project& project() { return *dispatcher.context().project(); }

    json import (const juce::File& file, double start, const std::string& trackId = {})
    {
        const auto clip =
            call (dispatcher, "clip.importAudio",
                  {{"trackId", trackId.empty() ? audio : trackId}, {"filePath", pathOf (file)}, {"start", start}})
                .at ("clip");
        pumpMessageLoop();
        return clip;
    }
};

constexpr double renderRate = 48000.0;

/** Golden range: 1.9 s .. 3.1 s, i.e. 0.1 s of silence, the whole clip (beat 4 = 2 s .. 3 s at 120 BPM), 0.1 s of
    silence. */
const tracktion::TimeRange goldenRange (tracktion::TimePosition::fromSeconds (1.9),
                                        tracktion::TimePosition::fromSeconds (3.1));

/** Renders the open project's master over goldenRange (48 kHz, block 512, 16-bit) and returns the samples. */
juce::AudioBuffer<float> renderGoldenRange (Fixture& f, const juce::File& file)
{
    vibe::RenderOptions options;
    options.sampleRate = renderRate;
    options.blockSize = 512;
    options.bitDepth = 16;

    const auto render = vibe::renderToWav (f.project(), goldenRange, file, options);
    INFO (render.error);
    REQUIRE (render.ok);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    REQUIRE (reader->numChannels == 2);

    juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

/** Checks the render of the imported sine and compares its left channel with the golden (ADR-016: mono). */
void checkSineGolden (Fixture& f, const juce::String& name)
{
    const auto stereo = renderGoldenRange (f, f.testEngine.tempDir().file (name + "-stereo.wav"));
    REQUIRE (stereo.getNumSamples() == static_cast<int> (std::llround (1.2 * renderRate)));

    // Independent of the golden: the mono file plays identically on both channels, is silent before 2 s and from
    // 3 s on, and in between it is the source sine (440 Hz, 0.5 amplitude) at the level of a centre-panned mono
    // source on a track and master at 0 dB (unity; before T-049 Tracktion's default -3 dB master volume, not a pan
    // law, made it -3 dB), sample-exact: no latency and no onset glitch (T-022: audio clips
    // play their file directly, see EngineHost.cpp; before, Tracktion's proxy WaveNode played 2 samples late).
    const auto clipStart = static_cast<int> (std::llround (0.1 * renderRate));
    const auto clipEnd = clipStart + static_cast<int> (renderRate);
    const auto source = vibe::test::sineBuffer (1.0, 440.0, renderRate, 1);
    const auto centreGain = 1.0f;

    float peakOutside = 0.0f;
    float maxDiff = 0.0f;
    for (int i = 0; i < stereo.getNumSamples(); ++i)
    {
        REQUIRE (juce::exactlyEqual (stereo.getSample (0, i), stereo.getSample (1, i)));
        if (i < clipStart || i >= clipEnd)
            peakOutside = std::max (peakOutside, std::abs (stereo.getSample (0, i)));
        else
            maxDiff = std::max (maxDiff,
                                std::abs (stereo.getSample (0, i) - centreGain * source.getSample (0, i - clipStart)));
    }
    CHECK (peakOutside < 1.0e-4f);
    // 16-bit source and render: a few LSB of quantisation (1 LSB = 3.05e-5); one sample off would be ~0.02.
    CHECK (maxDiff < 2.0e-4f);

    juce::AudioBuffer<float> mono (1, stereo.getNumSamples());
    mono.copyFrom (0, 0, stereo, 0, 0, stereo.getNumSamples());
    const auto monoFile = f.testEngine.tempDir().file (name + "-mono.wav");
    REQUIRE (vibe::test::writeWav (monoFile, mono, renderRate, 16));

    const auto result = vibe::test::compareWithGolden (monoFile, "audio-import-sine-440hz-1s-mono-16bit.wav");
    if (result.updated)
        WARN (result.message);
    INFO (result.message);
    CHECK (result.passed);
}
} // namespace

TEST_CASE ("T-021 AC1 importing a 1 s 440 Hz WAV at beat 4 creates a 2-beat audio clip and renders as the golden",
           "[golden][audio-import]")
{
    Fixture f;
    const auto clip = f.import (f.sine, 4);

    CHECK (clip.at ("kind") == "audio");
    CHECK (clip.at ("trackId") == f.audio);
    CHECK (juce::exactlyEqual (clip.at ("start").get<double>(), 4.0));
    CHECK (juce::exactlyEqual (clip.at ("length").get<double>(), 2.0)); // 1 s at 120 BPM
    CHECK (clip.at ("name") == "sine 440");
    CHECK (clip.at ("muted") == false);
    CHECK_FALSE (clip.contains ("noteCount"));
    const auto audioFile = clip.at ("audioFile").get<std::string>();
    INFO (audioFile);
    CHECK (audioFile.rfind ("audio/", 0) == 0);
    CHECK (vibe::model::isStoreFileName (juce::String (audioFile.substr (6))));
    CHECK (audioFile.substr (audioFile.size() - 4) == ".wav");

    // The stored name is the SHA-256 of the file's bytes.
    juce::FileInputStream sourceStream (f.sine);
    REQUIRE (sourceStream.openedOk());
    CHECK (audioFile == "audio/" + juce::SHA256 (sourceStream).toHexString().toStdString() + ".wav");

    // project.get reports the clip (and the snapshot passes the schema).
    const auto clips = call (f.dispatcher, "project.get").at ("tracks").at (0).at ("clips");
    REQUIRE (clips.size() == 1);
    CHECK (clips.at (0) == clip);
    (void)clips.at (0).get<vibe::schema::Clip>();

    checkSineGolden (f, "ac1");
}

TEST_CASE ("T-021 AC1 the clip length follows the tempo at import time", "[audio-import]")
{
    Fixture f;
    call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 90}});
    const auto clip = f.import (f.sine, 0);
    CHECK (juce::exactlyEqual (clip.at ("length").get<double>(), 1.5)); // 1 s at 90 BPM
}

TEST_CASE ("T-021 AC2 importing the same file twice stores exactly one file in audio/", "[audio-import]")
{
    Fixture f;

    SECTION ("never saved project: staging folder, then the first save")
    {
        const auto first = f.import (f.sine, 0);
        const auto second = f.import (f.sine, 8);
        CHECK (first.at ("audioFile") == second.at ("audioFile"));
        CHECK (first.at ("id") != second.at ("id"));

        // Same bytes under another name and folder: still the same stored file.
        const auto copy = f.testEngine.tempDir().file ("other/renamed.wav");
        REQUIRE (copy.getParentDirectory().createDirectory().wasOk());
        REQUIRE (f.sine.copyFileTo (copy));
        CHECK (f.import (copy, 16).at ("audioFile") == first.at ("audioFile"));

        const auto staging = f.project().audioRoot();
        CHECK (staging != juce::File{});
        CHECK (storeFiles (staging).size() == 1);

        const auto folder = f.testEngine.tempDir().file ("song.vibe");
        call (f.dispatcher, "project.save", {{"path", pathOf (folder)}});
        CHECK (f.project().audioRoot() == folder);
        const auto saved = storeFiles (folder);
        REQUIRE (saved.size() == 1);
        CHECK ("audio/" + saved[0].getFileName().toStdString() == first.at ("audioFile").get<std::string>());

        // Importing again into the saved project adds nothing.
        f.import (f.sine, 24);
        CHECK (storeFiles (folder).size() == 1);
    }

    SECTION ("saved project: the import goes straight into the project folder")
    {
        const auto folder = f.testEngine.tempDir().file ("saved.vibe");
        call (f.dispatcher, "project.save", {{"path", pathOf (folder)}});
        f.import (f.sine, 0);
        f.import (f.sine, 4);
        CHECK (storeFiles (folder).size() == 1);

        // A different file is a second entry.
        const auto other = f.testEngine.tempDir().file ("sine 220.wav");
        REQUIRE (vibe::test::writeSineWav (other, 0.5, 220.0));
        f.import (other, 8);
        CHECK (storeFiles (folder).size() == 2);
    }
}

namespace
{
/** project.get's audioFolder, checked: an absolute path of an existing folder that holds the audio file of every clip.
 */
juce::File audioFolderOf (Fixture& f)
{
    const auto project = call (f.dispatcher, "project.get");
    const juce::String path = juce::String::fromUTF8 (project.at ("audioFolder").get<std::string>().c_str());
    INFO (path);
    REQUIRE (juce::File::isAbsolutePath (path));
    const juce::File folder (path);
    CHECK (folder.isDirectory());
    for (const auto& track : project.at ("tracks"))
        for (const auto& clip : track.at ("clips"))
            if (const auto audioFile = juce::String (clip.at ("audioFile").get<std::string>());
                audioFile.startsWith ("audio/"))
                CHECK (folder.getChildFile (audioFile.fromFirstOccurrenceOf ("/", false, false)).existsAsFile());
    return folder;
}
} // namespace

TEST_CASE (
    "T-210 AC1 project.get returns the existing audio folder before the first save, after save, save as and open",
    "[audio][project]")
{
    Fixture f;
    const auto first = f.testEngine.tempDir().file ("First.vibe");
    const auto second = f.testEngine.tempDir().file ("Second.vibe");

    const auto temporary = audioFolderOf (f); // nothing imported yet: the folder exists already
    f.import (f.sine, 0);
    CHECK (audioFolderOf (f) == temporary);

    call (f.dispatcher, "project.save", {{"path", pathOf (first)}});
    CHECK (audioFolderOf (f) == first.getChildFile ("audio"));
    call (f.dispatcher, "project.save"); // in place
    CHECK (audioFolderOf (f) == first.getChildFile ("audio"));

    call (f.dispatcher, "project.save", {{"path", pathOf (second)}});
    CHECK (audioFolderOf (f) == second.getChildFile ("audio"));

    const auto opened = call (f.dispatcher, "project.open", {{"path", pathOf (first)}});
    CHECK (opened.at ("project").at ("audioFolder") == pathOf (first.getChildFile ("audio")));
    CHECK (audioFolderOf (f) == first.getChildFile ("audio"));
    for (int i = 0; i < 200 && temporary.exists(); ++i) // deleted in the background (T-215)
        pumpMessageLoop();
    CHECK_FALSE (temporary.exists()); // deleted with the project it belonged to

    // Undo keeps the folder: it is no part of the project's state.
    call (f.dispatcher, "track.create", {{"kind", "midi"}});
    call (f.dispatcher, "edit.undo");
    CHECK (audioFolderOf (f) == first.getChildFile ("audio"));

    const auto created = call (f.dispatcher, "project.new");
    const auto fresh = audioFolderOf (f);
    CHECK (created.at ("project").at ("audioFolder") == pathOf (fresh));
    CHECK (fresh != temporary);
}

TEST_CASE ("T-210 AC1 version.diff reports no change for the audio folder", "[audio][project][versions]")
{
    Fixture f;
    f.import (f.sine, 0);
    const auto unsaved = vibe::versioning::diffStateOf (f.project());
    CHECK_FALSE (unsaved.project.audioFolder.has_value());

    call (f.dispatcher, "project.save", {{"path", pathOf (f.testEngine.tempDir().file ("Song.vibe"))}});
    const auto saved = vibe::versioning::diffStateOf (f.project());
    CHECK (json (unsaved.project) == json (saved.project));
    CHECK (vibe::versioning::diffStates (unsaved, saved).changeCount == 0);

    const auto version = call (f.dispatcher, "version.save", {{"name", "One"}}).at ("version").at ("id");
    const auto diff = call (f.dispatcher, "version.diff", {{"from", version}, {"to", "current"}});
    CHECK (diff.at ("changeCount") == 0);
    CHECK (diff.at ("changes").empty());
}

TEST_CASE ("T-210 AC1 a missing audio folder is created again, a missing project folder is not", "[audio][project]")
{
    Fixture f;
    const auto folder = f.testEngine.tempDir().file ("Song.vibe");
    call (f.dispatcher, "project.save", {{"path", pathOf (folder)}});

    // For example a checkout: version control does not keep an empty folder.
    REQUIRE (folder.getChildFile ("audio").deleteRecursively());
    call (f.dispatcher, "project.open", {{"path", pathOf (folder)}});
    CHECK (audioFolderOf (f) == folder.getChildFile ("audio"));

    REQUIRE (folder.deleteRecursively());
    CHECK_FALSE (call (f.dispatcher, "project.get").contains ("audioFolder"));
    CHECK_FALSE (folder.exists());
}

TEST_CASE ("T-021 AC2 a missing or unsupported file returns not_found / invalid_params and changes nothing",
           "[audio-import]")
{
    Fixture f;
    const auto folder = f.testEngine.tempDir().file ("errors.vibe");
    call (f.dispatcher, "project.save", {{"path", pathOf (folder)}});
    f.import (f.sine, 0); // one stored file and one clip before the failures
    const auto before = call (f.dispatcher, "project.get");
    const auto storedBefore = storeFiles (folder).size();

    const auto expectUnchanged = [&]
    {
        CHECK (call (f.dispatcher, "project.get") == before);
        CHECK (storeFiles (folder).size() == storedBefore);
        // No hidden temporary copies left behind either.
        CHECK (folder.getChildFile ("audio").findChildFiles (juce::File::findFiles, false, "*").size() == storedBefore);
    };

    SECTION ("missing file: not_found with data.path")
    {
        const auto missing = f.testEngine.tempDir().file ("missing.wav");
        const auto result = callExpectingError (f.dispatcher, "clip.importAudio",
                                                {{"trackId", f.audio}, {"filePath", pathOf (missing)}, {"start", 4}},
                                                ErrorCode::notFound);
        CHECK (result.error().data.at ("path").get<std::string>() == pathOf (missing));
        expectUnchanged();
    }

    SECTION ("not audio (text named .wav), truncated header, empty file, folder: invalid_params")
    {
        const auto text = f.testEngine.tempDir().file ("notes.wav");
        REQUIRE (text.replaceWithText ("this is not audio"));
        const auto empty = f.testEngine.tempDir().file ("empty.flac");
        REQUIRE (empty.create().wasOk());
        juce::MemoryBlock wavBytes;
        REQUIRE (f.sine.loadFileAsData (wavBytes));
        const auto truncated = f.testEngine.tempDir().file ("truncated.wav");
        REQUIRE (truncated.replaceWithData (wavBytes.getData(), 20));
        const auto mp3 = f.testEngine.tempDir().file ("song.mp3");
        REQUIRE (mp3.replaceWithText ("ID3 not really"));

        for (const auto& file : {text, empty, truncated, mp3, f.testEngine.tempDir().path()})
        {
            const auto result = callExpectingError (f.dispatcher, "clip.importAudio",
                                                    {{"trackId", f.audio}, {"filePath", pathOf (file)}, {"start", 4}},
                                                    ErrorCode::invalidParams);
            CHECK (result.error().data.at ("path") == "params.filePath");
            expectUnchanged();
        }
    }

    SECTION ("relative path, MIDI track, unknown track, overlap")
    {
        auto result = callExpectingError (f.dispatcher, "clip.importAudio",
                                          {{"trackId", f.audio}, {"filePath", "sine.wav"}, {"start", 4}},
                                          ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.filePath");

        result = callExpectingError (f.dispatcher, "clip.importAudio",
                                     {{"trackId", f.midi}, {"filePath", pathOf (f.sine)}, {"start", 4}},
                                     ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.trackId");

        callExpectingError (f.dispatcher, "clip.importAudio",
                            {{"trackId", "no-such-track"}, {"filePath", pathOf (f.sine)}, {"start", 4}},
                            ErrorCode::trackNotFound);

        // The existing clip covers beats 0..2; 1.5 would overlap, 2 only touches.
        result = callExpectingError (f.dispatcher, "clip.importAudio",
                                     {{"trackId", f.audio}, {"filePath", pathOf (f.sine)}, {"start", 1.5}},
                                     ErrorCode::clipOverlap);
        CHECK (result.error().data.at ("clipId") == before.at ("tracks").at (0).at ("clips").at (0).at ("id"));
        expectUnchanged();
        f.import (f.sine, 2);
    }
}

TEST_CASE ("T-021 AC2 AIFF and FLAC files are imported and stored under their detected format", "[audio-import]")
{
    Fixture f;
    const auto buffer = vibe::test::sineBuffer (0.5, 440.0, renderRate, 2);

    juce::AiffAudioFormat aiff;
    const auto aiffFile = f.testEngine.tempDir().file ("stereo.aif");
    REQUIRE (vibe::test::writeAudioFile (aiff, aiffFile, buffer, renderRate));
    juce::FlacAudioFormat flac;
    const auto flacFile = f.testEngine.tempDir().file ("stereo.flac");
    REQUIRE (vibe::test::writeAudioFile (flac, flacFile, buffer, renderRate));
    // A FLAC file with a misleading extension is stored as .flac (the content decides).
    const auto disguised = f.testEngine.tempDir().file ("disguised.wav");
    REQUIRE (
        vibe::test::writeAudioFile (flac, disguised, vibe::test::sineBuffer (0.25, 330.0, renderRate, 1), renderRate));

    const auto aiffClip = f.import (aiffFile, 0);
    CHECK (juce::exactlyEqual (aiffClip.at ("length").get<double>(), 1.0));
    CHECK (aiffClip.at ("audioFile").get<std::string>().ends_with (".aiff"));

    const auto flacClip = f.import (flacFile, 4);
    CHECK (juce::exactlyEqual (flacClip.at ("length").get<double>(), 1.0));
    CHECK (flacClip.at ("audioFile").get<std::string>().ends_with (".flac"));

    const auto disguisedClip = f.import (disguised, 8);
    CHECK (juce::exactlyEqual (disguisedClip.at ("length").get<double>(), 0.5));
    CHECK (disguisedClip.at ("audioFile").get<std::string>().ends_with (".flac"));

    // Both play: the render of the FLAC clip (beats 4..6 = 2..3 s) is not silent.
    vibe::RenderOptions options;
    options.bitDepth = 32;
    const auto file = f.testEngine.tempDir().file ("formats.wav");
    const auto render = vibe::renderToWav (
        f.project(), {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (4.5)}, file, options);
    INFO (render.error);
    REQUIRE (render.ok);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> rendered (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&rendered, 0, rendered.getNumSamples(), 0, true, true));
    for (const double second : {0.25, 2.25, 4.1})
    {
        INFO ("at " << second << " s");
        CHECK (rendered.getMagnitude (static_cast<int> (second * renderRate), 4800) > 0.3f);
    }
}

TEST_CASE ("T-021 AC3 save as to a new folder, then open after deleting the source renders identically",
           "[golden][audio-import][project]")
{
    Fixture f;
    const auto source = f.testEngine.tempDir().file ("source/take.wav");
    REQUIRE (source.getParentDirectory().createDirectory().wasOk());
    REQUIRE (vibe::test::writeSineWav (source));

    const auto first = f.testEngine.tempDir().file ("first.vibe");
    const auto second = f.testEngine.tempDir().file ("elsewhere/second.vibe");

    SECTION ("imported into a saved project, then saved as")
    {
        call (f.dispatcher, "project.save", {{"path", pathOf (first)}});
        f.import (source, 4);
        call (f.dispatcher, "project.save", {{"path", pathOf (second)}});
    }

    SECTION ("imported before the first save, saved, then saved as")
    {
        f.import (source, 4);
        call (f.dispatcher, "project.save", {{"path", pathOf (first)}});
        call (f.dispatcher, "project.save", {{"path", pathOf (second)}});
    }

    const auto before = call (f.dispatcher, "project.get");
    CHECK (storeFiles (second).size() == 1);

    // Delete the source and the first project folder: only the save-as folder is left.
    REQUIRE (source.deleteFile());
    REQUIRE (first.deleteRecursively());
    call (f.dispatcher, "project.new");
    pumpMessageLoop();

    const auto opened = call (f.dispatcher, "project.open", {{"path", pathOf (second)}}).at ("project");
    pumpMessageLoop();
    CHECK (opened.at ("tracks") == before.at ("tracks"));
    CHECK (f.project().audioRoot() == second);

    checkSineGolden (f, "ac3");
}

TEST_CASE ("T-021 a never-saved project's staging folder is removed with the project", "[audio-import]")
{
    Fixture f;
    f.import (f.sine, 0);
    const auto staging = f.project().audioRoot();
    CHECK (storeFiles (staging).size() == 1);

    call (f.dispatcher, "project.new");
    for (int i = 0; i < 200 && staging.exists(); ++i) // deleted in the background (T-215)
        pumpMessageLoop();
    CHECK_FALSE (staging.exists());
}

TEST_CASE ("T-021 AC4 importing audio is undoable; the stored file stays", "[audio-import]")
{
    Fixture f;
    const auto empty = call (f.dispatcher, "project.get");

    const auto clip = f.import (f.sine, 4);
    const auto withClip = call (f.dispatcher, "project.get");
    CHECK (withClip.at ("tracks").at (0).at ("clips").size() == 1);

    call (f.dispatcher, "edit.undo");
    pumpMessageLoop();
    CHECK (call (f.dispatcher, "project.get") == empty);
    CHECK (storeFiles (f.project().audioRoot()).size() == 1);

    call (f.dispatcher, "edit.redo");
    pumpMessageLoop();
    CHECK (call (f.dispatcher, "project.get") == withClip);

    // The clip renders after redo too, and can be deleted (and the deletion undone).
    call (f.dispatcher, "clip.delete", {{"clipId", clip.at ("id")}});
    pumpMessageLoop();
    CHECK (call (f.dispatcher, "project.get") == empty);
    call (f.dispatcher, "edit.undo");
    pumpMessageLoop();
    CHECK (call (f.dispatcher, "project.get") == withClip);
    checkSineGolden (f, "ac4");
}
