// T-119: clip looping (clip.setLoop); rules in docs/decisions/T-119.md.
// AC1: a looped clip renders the same audio as separate copies, MIDI and audio, without a click at the repeats.
// AC2: notes.update on one note changes every repeat in the render.
// AC3: clip.setLoop, resize, setStart, move and duplicate on looped clips undo exactly and survive save/open and a
//      tempo change.
// Also: switching the loop off, validation, commands without support for looped clips yet, version.diff.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

extern "C" int vibeTracktionExactLoopsPatched();

using Catch::Approx;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double renderRate = 48000.0;

juce::AudioBuffer<float> readFile (const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                     static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

float largestDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    float largest = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            largest = std::max (largest, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    return largest;
}

/** Deterministic noise with a slowly changing level: a wrong or shifted sample shows as a large difference. */
juce::AudioBuffer<float> noise (int length, int channels = 1)
{
    juce::Random random (119);
    juce::AudioBuffer<float> buffer (channels, length);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < length; ++i)
            buffer.setSample (ch, i,
                              (random.nextFloat() - 0.5f) *
                                  (0.4f + 0.4f * static_cast<float> (i) / static_cast<float> (length)));
    return buffer;
}

json note (int pitch, double start, double length)
{
    return json{{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", 100}};
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string audioTrack;
    std::string midiTrack;

    Fixture()
    {
        run ("project.new");
        audioTrack = createTrack ("audio");
        midiTrack = createTrack ("midi");
        run ("device.addInstrument", {{"trackId", midiTrack}});
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        pumpMessageLoop();
        return result.value();
    }

    /** Runs a command that must fail with `code` at `path` and change nothing. */
    void fails (std::string_view method, const json& params, const std::string& path,
                ErrorCode code = ErrorCode::invalidParams)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        if (!path.empty())
            CHECK (result.error().data.at ("path") == path);
        pumpMessageLoop();
        CHECK (snapshot() == before);
        CHECK (undoSteps() == steps);
    }

    std::string createTrack (const std::string& kind)
    {
        return run ("track.create", {{"kind", kind}}).at ("track").at ("id").get<std::string>();
    }

    std::string midiClip (double start, double length, const json& notes)
    {
        const auto id = run ("clip.createMidi", {{"trackId", midiTrack}, {"start", start}, {"length", length}})
                            .at ("clip")
                            .at ("id")
                            .get<std::string>();
        run ("notes.add", {{"clipId", id}, {"notes", notes}});
        return id;
    }

    std::string importFile (const juce::File& file, double start)
    {
        return run ("clip.importAudio",
                    {{"trackId", audioTrack}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
            .at ("clip")
            .at ("id")
            .get<std::string>();
    }

    std::string audioClip (double start, const juce::AudioBuffer<float>& buffer, double rate = renderRate)
    {
        const auto file = testEngine.tempDir().file ("source.wav");
        REQUIRE (vibe::test::writeWav (file, buffer, rate, 24));
        return importFile (file, start);
    }

    json setLoop (const std::string& clip, const json& extra = json::object())
    {
        json params{{"clipId", clip}, {"enabled", true}};
        params.update (extra);
        return run ("clip.setLoop", params).at ("clip");
    }

    json clip (const std::string& id)
    {
        const auto project = run ("project.get");
        for (const auto& track : project.at ("tracks"))
            for (const auto& c : track.at ("clips"))
                if (c.at ("id") == id)
                    return c;
        FAIL ("clip not found");
        return {};
    }

    json notes (const std::string& id) { return run ("notes.list", {{"clipId", id}}).at ("notes"); }

    /** Tempo and tracks, with the notes of every MIDI clip. */
    std::string snapshot()
    {
        const auto project = run ("project.get");
        auto text = project.at ("tempoBpm").dump() + project.at ("tracks").dump();
        for (const auto& track : project.at ("tracks"))
            for (const auto& c : track.at ("clips"))
                if (c.at ("kind") == "midi")
                    text += notes (c.at ("id").get<std::string>()).dump();
        return text;
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    /** Offline render (48 kHz, 32-bit float) of the first `beats` beats. */
    juce::AudioBuffer<float> render (double beats)
    {
        const auto seconds = beats * 60.0 / run ("transport.get").at ("tempoBpm").get<double>();
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            *dispatcher.context().project(),
            {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds)}, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        return readFile (file);
    }

    /** Puts `count` copies of the clip one after another (the clip itself is the first). */
    void repeatWithCopies (const std::string& id, int count)
    {
        const auto first = clip (id);
        const auto start = first.at ("start").get<double>();
        const auto length = first.at ("length").get<double>();
        for (int i = 1; i < count; ++i)
            run ("clip.duplicate", {{"clipId", id}, {"start", start + i * length}});
    }

    /** Runs the command as one undo step and checks that undo and redo restore the project exactly. */
    json undoable (std::string_view method, const json& params)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        auto result = run (method, params);
        const auto after = snapshot();
        INFO (std::string (method) << " " << params.dump());
        CHECK (after != before);
        CHECK (undoSteps() == steps + 1);
        run ("edit.undo");
        CHECK (snapshot() == before);
        run ("edit.redo");
        CHECK (snapshot() == after);
        return result;
    }

    void saveAndOpen()
    {
        const auto folder = testEngine.tempDir().file ("loops.vibe").getFullPathName().toStdString();
        run ("project.save", {{"path", folder}});
        run ("project.new");
        run ("project.open", {{"path", folder}});
    }
};
} // namespace

TEST_CASE ("T-119 AC1 a 1-bar MIDI loop resized to 8 bars renders the same audio as 8 copies", "[clip-loop]")
{
    // The second case has a bar that is no whole number of samples and a loop length that is no binary fraction.
    const auto [tempo, bar] = GENERATE (std::pair{240.0, 4.0}, std::pair{233.0, 3.7});
    CAPTURE (tempo, bar);
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});
    // The last note ends at the loop end and the first one has the same pitch, so notes touch at every repeat; the
    // note at 3 runs past the loop end and is cut there.
    const auto id = f.midiClip (
        0, bar, json::array ({note (60, 0, 1), note (64, 1.3, 0.5), note (60, 2.5, bar - 2.5), note (67, 3, 2)}));

    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 8 * bar}});
    const auto looped = f.render (8 * bar + 1);
    f.run ("edit.undo");
    f.run ("edit.undo");
    f.repeatWithCopies (id, 8);
    const auto copies = f.render (8 * bar + 1);

    CHECK (copies.getMagnitude (0, copies.getNumSamples()) > 0.05f);
    CHECK (largestDifference (looped, copies) < 1.0e-4f);
}

TEST_CASE ("T-119 AC1 an audio loop renders the same audio as copies, sample by sample", "[clip-loop]")
{
    CHECK (vibeTracktionExactLoopsPatched() == 1);

    // At 133 BPM a bar has 86616.54 samples: rounding the loop to whole samples would shift repeat 8 by 3 samples.
    const auto tempo = GENERATE (120.0, 133.0, 999.0);
    const auto channels = GENERATE (1, 2);
    CAPTURE (tempo, channels);
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});

    const auto oneBar = 4.0 * 60.0 / tempo;
    const auto source = noise (static_cast<int> (std::ceil (oneBar * 1.5 * renderRate)), channels);
    const auto id = f.audioClip (0, source);
    f.run ("clip.resize", {{"clipId", id}, {"length", 4}});
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 32}});
    const auto looped = f.render (33);
    f.run ("edit.undo");
    f.run ("edit.undo");
    f.repeatWithCopies (id, 8);
    const auto copies = f.render (33);

    CHECK (copies.getMagnitude (0, copies.getNumSamples()) > 0.1f);
    CHECK (largestDifference (looped, copies) < 1.0e-4f);
}

TEST_CASE ("T-119 AC1 a seamless audio loop has no click at the repeats", "[clip-loop]")
{
    // 44.1 kHz: resampled while playing; the loop runs through the resampler without restarting it.
    const auto fileRate = GENERATE (48000.0, 44100.0);
    CAPTURE (fileRate);
    Fixture f;
    // 0.5 s = 1 beat at 120 BPM holds exactly 220 periods of 440 Hz: looped, it is one uninterrupted sine.
    const auto id = f.audioClip (0, vibe::test::sineBuffer (0.5, 440.0, fileRate, 1), fileRate);
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 16}});
    const auto looped = f.render (16);

    f.run ("clip.delete", {{"clipId", id}});
    f.audioClip (0, vibe::test::sineBuffer (8.0, 440.0, fileRate, 1), fileRate);
    const auto uninterrupted = f.render (16);
    CHECK (uninterrupted.getMagnitude (0, uninterrupted.getNumSamples()) > 0.4f);
    CHECK (largestDifference (looped, uninterrupted) < 1.0e-4f);
}

TEST_CASE ("T-119 AC1 a resampled audio loop does not drift away from copies", "[clip-loop]")
{
    // One bar at 128 BPM has 82687.5 samples at 44.1 kHz. Repeating a rounded loop would be 15 samples off at the last
    // repeat. Copies restart the resampler at each join and the loop does not, so the two differ by up to about one
    // sample, and by more next to the joins: only the inside of each bar is compared, and the difference may not grow.
    constexpr int repeats = 32;
    constexpr double fileRate = 44100.0;
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", 128}});
    const auto id = f.audioClip (0, vibe::test::sineBuffer (2.0, 440.0, fileRate, 1), fileRate);
    f.run ("clip.resize", {{"clipId", id}, {"length", 4}});
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 4 * repeats}});
    const auto looped = f.render (4 * repeats);
    f.run ("edit.undo");
    f.run ("edit.undo");
    f.repeatWithCopies (id, repeats);
    const auto copies = f.render (4 * repeats);
    REQUIRE (looped.getNumSamples() == copies.getNumSamples());

    constexpr int bar = 90000;  // samples at 48 kHz
    constexpr int margin = 480; // 10 ms
    const auto difference = [&] (int repeat)
    {
        float largest = 0.0f;
        for (int i = repeat * bar + margin; i < (repeat + 1) * bar - margin; ++i)
            largest = std::max (largest, std::abs (looped.getSample (0, i) - copies.getSample (0, i)));
        return largest;
    };
    REQUIRE (copies.getNumSamples() >= repeats * bar);
    CHECK (copies.getMagnitude (31 * bar + margin, bar - 2 * margin) > 0.4f);
    // One sample of the file is a difference of at most 0.031 here. Measured: at most 0.034 in every repeat; without
    // the Tracktion patch it grows by about 0.016 per repeat, to about 0.48.
    for (int repeat = 0; repeat < repeats; ++repeat)
    {
        CAPTURE (repeat);
        CHECK (difference (repeat) < 0.045f);
    }
}

TEST_CASE ("T-119 a loop starts anywhere in the file, and is silent after the end of the file", "[clip-loop]")
{
    const bool flac = GENERATE (false, true);
    CAPTURE (flac);
    Fixture f;
    // 1.5 beats of audio (0.75 s) looped from beat 0.5 with length 2: 1 beat of sound, 1 beat of silence.
    const auto source = noise (36000);
    juce::FlacAudioFormat flacFormat;
    juce::WavAudioFormat wavFormat;
    const auto file = f.testEngine.tempDir().file (flac ? "short.flac" : "short.wav");
    REQUIRE (vibe::test::writeAudioFile (flac ? static_cast<juce::AudioFormat&> (flacFormat) : wavFormat, file, source,
                                         renderRate));
    const auto id = f.importFile (file, 0);
    const auto clip = f.setLoop (id, {{"loopStart", 0.5}, {"loopLength", 2}});
    CHECK (clip.at ("loop") == json{{"start", 0.5}, {"length", 2.0}, {"offset", 1.5}}); // content keeps its position
    CHECK (clip.at ("offset") == 2.0);
    f.run ("clip.resize", {{"clipId", id}, {"length", 12}});
    const auto rendered = f.render (12);

    float largest = 0.0f;
    for (int i = 0; i < rendered.getNumSamples(); ++i)
    {
        const auto inLoop = (i + 36000) % 48000;
        const auto expected = inLoop < 24000 ? source.getSample (0, 12000 + inLoop) : 0.0f;
        largest = std::max (largest, std::abs (rendered.getSample (0, i) - expected));
    }
    CHECK (largest < 1.0e-4f);
}

TEST_CASE ("T-119 AC2 changing one note through notes.update changes all repeats in the render", "[clip-loop]")
{
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", 240}});
    const auto id = f.midiClip (0, 4, json::array ({note (60, 0, 1), note (64, 2, 1)}));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 32}});
    CHECK (f.clip (id).at ("noteCount") == 2); // stored once
    const auto before = f.render (32);

    f.run ("notes.update", {{"clipId", id}, {"notes", json::array ({{{"id", "n2"}, {"pitch", 72}}})}});
    const auto after = f.render (32);

    const auto bar = static_cast<int> (renderRate);
    for (int repeat = 0; repeat < 8; ++repeat)
    {
        CAPTURE (repeat);
        float difference = 0.0f;
        for (int i = repeat * bar + bar / 2; i < repeat * bar + bar * 3 / 4; ++i)
            difference = std::max (difference, std::abs (before.getSample (0, i) - after.getSample (0, i)));
        CHECK (difference > 0.01f);
    }

    // And the result is what 8 separate clips with the changed note play.
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", false}});
    CHECK (f.clip (id).at ("length") == 4.0);
    f.repeatWithCopies (id, 8);
    CHECK (largestDifference (after, f.render (32)) < 1.0e-4f);
}

TEST_CASE ("T-119 AC3 commands on looped clips undo exactly and survive save and open", "[clip-loop]")
{
    const bool audio = GENERATE (false, true);
    CAPTURE (audio);
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", 133}});
    const auto id = audio ? f.audioClip (8, noise (static_cast<int> (4.0 * 60.0 / 133.0 * renderRate) + 1000))
                          : f.midiClip (8, 4, json::array ({note (60, 0, 1), note (64, 3, 1)}));

    const auto looped = f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopLength", 4}}).at ("clip");
    CHECK (looped.at ("loop") == json{{"start", 0.0}, {"length", 4.0}, {"offset", 0.0}});

    // No upper limit from the content, for audio either.
    CHECK (f.undoable ("clip.resize", {{"clipId", id}, {"length", 1000}}).at ("clip").at ("length") == 1000.0);
    f.undoable ("clip.resize", {{"clipId", id}, {"length", 18}});

    // The left edge moves inside the loop (8 -> 9.3), past several repeats, and to the left of the first start.
    CHECK (f.undoable ("clip.setStart", {{"clipId", id}, {"start", 9.3}}).at ("clip").at ("loop").at ("offset") == 1.3);
    CHECK (f.undoable ("clip.setStart", {{"clipId", id}, {"start", 19}}).at ("clip").at ("loop").at ("offset") == 3.0);
    const auto extended = f.undoable ("clip.setStart", {{"clipId", id}, {"start", 5}});
    CHECK (extended.at ("clip").at ("loop").at ("offset") == 1.0);
    CHECK (extended.at ("clip").at ("length") == 21.0);
    CHECK (extended.at ("removedNoteIds").empty());
    if (!audio)
        CHECK (f.notes (id).size() == 2);

    const auto moved = f.undoable ("clip.move", {{"clipId", id}, {"start", 6.5}}).at ("clip");
    CHECK (moved.at ("loop") == json{{"start", 0.0}, {"length", 4.0}, {"offset", 1.0}});
    CHECK (moved.at ("length") == 21.0);
    const auto copy = f.undoable ("clip.duplicate", {{"clipId", id}}).at ("clip");
    CHECK (copy.at ("start") == 27.5);
    CHECK (copy.at ("length") == 21.0);
    CHECK (copy.at ("loop") == moved.at ("loop"));

    f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 1}, {"loopLength", 2.5}});
    f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", false}});
    f.run ("edit.undo");

    const auto before = f.snapshot();
    const auto sound = f.render (50);
    f.saveAndOpen();
    CHECK (f.snapshot() == before);
    CHECK (largestDifference (f.render (50), sound) < 1.0e-6f);
}

TEST_CASE ("T-119 AC3 every repeat keeps its song position when the left edge moves", "[clip-loop]")
{
    const bool audio = GENERATE (false, true);
    CAPTURE (audio);
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", 200}});
    const auto id = audio ? f.audioClip (0, noise (static_cast<int> (4.0 * 60.0 / 200.0 * renderRate)))
                          : f.midiClip (0, 4, json::array ({note (60, 0, 1), note (64, 3, 0.5)}));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 16}});
    const auto whole = f.render (16);

    // Trimmed to 5.5, between the notes: silent up to there, and from there on the same.
    f.run ("clip.setStart", {{"clipId", id}, {"start", 5.5}});
    const auto trimmed = f.render (16);
    const auto start = static_cast<int> (std::llround (5.5 * 0.3 * renderRate));
    CHECK (juce::exactlyEqual (trimmed.getMagnitude (0, start), 0.0f));
    // MIDI: the release tail of the note before the cut is gone, so compare from the next note on (beat 7).
    const auto from = audio ? start : static_cast<int> (std::llround (7.0 * 0.3 * renderRate));
    float largest = 0.0f;
    for (int i = from; i < whole.getNumSamples(); ++i)
        largest = std::max (largest, std::abs (whole.getSample (0, i) - trimmed.getSample (0, i)));
    CHECK (trimmed.getMagnitude (from, trimmed.getNumSamples() - from) > 0.05f);
    CHECK (largest < 1.0e-4f);

    // Extended back to 0 it is the clip from before.
    f.run ("clip.setStart", {{"clipId", id}, {"start", 0}});
    CHECK (f.clip (id).at ("loop").at ("offset") == 0.0);
    CHECK (largestDifference (whole, f.render (16)) < 1.0e-6f);
}

TEST_CASE ("T-119 AC3 a looped clip keeps its beats across tempo changes; audio keeps its natural speed",
           "[clip-loop][tempo]")
{
    const bool audio = GENERATE (false, true);
    CAPTURE (audio);
    Fixture f;
    // Audio: 2 beats at 120 BPM.
    const auto source = noise (48000);
    const auto id = audio ? f.audioClip (4, source) : f.midiClip (4, 2, json::array ({note (60, 0.5, 1)}));
    f.setLoop (id, {{"loopStart", 0.5}, {"loopLength", 1}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 9}});
    f.run ("clip.setStart", {{"clipId", id}, {"start", 4.25}});
    const auto before = f.clip (id);
    REQUIRE (before.at ("loop") == json{{"start", 0.5}, {"length", 1.0}, {"offset", 0.75}});

    for (const double tempo : {187.0, 60.0, 120.01})
    {
        CAPTURE (tempo);
        f.undoable ("transport.setTempo", {{"tempoBpm", tempo}});
        const auto now = f.clip (id);
        CHECK (now.at ("start") == 4.25);
        CHECK (now.at ("length") == 8.75);
        CHECK (now.at ("loop").at ("length") == 1.0);
        CHECK (now.at ("loop").at ("offset") == 0.75);
        // An audio loop still starts at 0.25 s in the file.
        const auto expectedStart = audio ? 0.25 * tempo / 60.0 : 0.5;
        CHECK (now.at ("loop").at ("start").get<double>() == Approx (expectedStart).margin (1.0e-8));
    }

    if (audio)
    {
        // At 60 BPM each 1-beat repeat plays the file from 0.25 s on: 0.75 s of audio, then 0.25 s of silence.
        f.run ("transport.setTempo", {{"tempoBpm", 60}});
        const auto rendered = f.render (13);
        float largest = 0.0f;
        for (int i = static_cast<int> (5.0 * renderRate); i < static_cast<int> (13.0 * renderRate); ++i)
        {
            const auto inLoop = (i - static_cast<int> (4.5 * renderRate)) % 48000; // 4.25 - 0.75 = 3.5, + 1
            const auto expected = inLoop < 36000 ? source.getSample (0, 12000 + inLoop) : 0.0f;
            largest = std::max (largest, std::abs (rendered.getSample (0, i) - expected));
        }
        CHECK (largest < 1.0e-4f);
        f.run ("edit.undo");
    }
    for (int i = 0; i < 3; ++i)
        f.run ("edit.undo");
    CHECK (f.clip (id) == before);
}

TEST_CASE ("T-119 switching the loop off keeps the first repeat as it sounds", "[clip-loop]")
{
    Fixture f;
    SECTION ("MIDI, from the middle of a repeat: notes are rebased, a sounding one is cut, earlier ones are removed")
    {
        const auto id = f.midiClip (
            0, 10,
            json::array ({note (60, 0, 1), note (62, 4, 0.5), note (64, 5, 2), note (65, 7, 0.5), note (67, 8.5, 1)}));
        f.run ("clip.resize", {{"clipId", id}, {"length", 8}});
        f.setLoop (id, {{"loopStart", 4}});
        CHECK (f.clip (id).at ("loop") == json{{"start", 4.0}, {"length", 4.0}, {"offset", 0.0}});
        f.run ("clip.setStart", {{"clipId", id}, {"start", 2}}); // content beat 6
        const auto result = f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", false}});
        CHECK (result.at ("removedNoteIds") == json::array ({"n1", "n2"}));
        CHECK_FALSE (result.at ("clip").contains ("loop"));
        CHECK (result.at ("clip").at ("start") == 2.0);
        CHECK (result.at ("clip").at ("length") == 2.0); // to the end of that repeat
        const auto notes = f.notes (id);
        REQUIRE (notes.size() == 3);
        CHECK (notes[0].at ("id") == "n3"); // 5..7 -> its rest from 6 on
        CHECK (notes[0].at ("start") == 0.0);
        CHECK (notes[0].at ("length") == 1.0);
        CHECK (notes[1].at ("start") == 1.0);
        CHECK (notes[2].at ("start") == 2.5); // was outside the loop, and is hidden behind the clip end
    }
    SECTION ("a clip shorter than its loop keeps its length")
    {
        const auto id = f.midiClip (0, 4, json::array ({note (60, 0, 1)}));
        f.setLoop (id);
        f.run ("clip.resize", {{"clipId", id}, {"length", 3}});
        const auto result = f.run ("clip.setLoop", {{"clipId", id}, {"enabled", false}});
        CHECK (result.at ("clip").at ("length") == 3.0);
        CHECK (result.at ("removedNoteIds").empty());
    }
    SECTION ("audio: up to the loop end, or the file end if it comes first; the clip can grow in the file again")
    {
        const auto id = f.audioClip (0, noise (48000)); // 2 beats
        f.setLoop (id, {{"loopStart", 0.5}, {"loopLength", 1}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 9}});
        auto clip = f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", false}}).at ("clip");
        CHECK (clip.at ("offset") == 1.0); // loop offset 0.5
        CHECK (clip.at ("length") == 0.5);
        f.run ("clip.resize", {{"clipId", id}, {"length", 1}});
        f.fails ("clip.resize", {{"clipId", id}, {"length", 1.5}}, "params.length");

        f.setLoop (id, {{"loopStart", 1}, {"loopLength", 4}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 20}});
        clip = f.run ("clip.setLoop", {{"clipId", id}, {"enabled", false}}).at ("clip");
        CHECK (clip.at ("offset") == 1.0);
        CHECK (clip.at ("length") == 1.0);
    }
    SECTION ("audio that starts in the silence after the file end plays from the loop start instead")
    {
        const auto id = f.audioClip (0, noise (48000)); // 2 beats
        f.setLoop (id, {{"loopLength", 4}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 20}});
        f.run ("clip.setStart", {{"clipId", id}, {"start", 3}});
        const auto clip = f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", false}}).at ("clip");
        CHECK (clip.at ("start") == 3.0);
        CHECK (clip.at ("offset") == 0.0);
        CHECK (clip.at ("length") == 2.0);
    }
}

TEST_CASE ("T-119 clip.setLoop validation and no-ops", "[clip-loop]")
{
    Fixture f;
    const auto midi = f.midiClip (0, 8, json::array ({note (60, 0, 1)}));
    const auto audio = f.audioClip (0, noise (48000)); // 2 beats

    f.fails ("clip.setLoop", {{"clipId", "nope"}, {"enabled", true}}, "", ErrorCode::clipNotFound);
    f.fails ("clip.setLoop", {{"clipId", midi}, {"enabled", true}, {"loopStart", -1}}, "params.loopStart");
    f.fails ("clip.setLoop", {{"clipId", midi}, {"enabled", true}, {"loopStart", 8}}, "params.loopStart");
    f.fails ("clip.setLoop", {{"clipId", midi}, {"enabled", true}, {"loopLength", 0.01}}, "params.loopLength");
    f.fails ("clip.setLoop", {{"clipId", midi}, {"enabled", true}, {"loopLength", 1.0e12}}, "params.loopLength");
    f.fails ("clip.setLoop", {{"clipId", midi}, {"enabled", false}, {"loopLength", 1}}, "params.loopLength");
    f.fails ("clip.setLoop", {{"clipId", audio}, {"enabled", true}, {"loopStart", 2}, {"loopLength", 1}},
             "params.loopStart");

    auto steps = f.undoSteps();
    f.run ("clip.setLoop", {{"clipId", midi}, {"enabled", false}});
    CHECK (f.undoSteps() == steps);
    f.setLoop (midi, {{"loopStart", 2}});
    CHECK (f.clip (midi).at ("loop") == json{{"start", 2.0}, {"length", 6.0}, {"offset", 4.0}});
    steps = f.undoSteps();
    f.setLoop (midi);
    f.setLoop (midi, {{"loopStart", 2}, {"loopLength", 6}});
    CHECK (f.undoSteps() == steps);

    // Notes: any position before the loop end, also beyond the clip length.
    f.run ("clip.resize", {{"clipId", midi}, {"length", 1}});
    f.run ("notes.add", {{"clipId", midi}, {"notes", json::array ({note (60, 7.5, 1)})}});
    f.fails ("notes.add", {{"clipId", midi}, {"notes", json::array ({note (60, 8, 1)})}}, "params.notes[0].start");
    f.fails ("notes.update", {{"clipId", midi}, {"notes", json::array ({{{"id", "n1"}, {"start", 8}}})}},
             "params.notes[0].start");
}

TEST_CASE ("T-119 commands without support for looped clips refuse them and change nothing", "[clip-loop]")
{
    Fixture f;
    const auto midi = f.midiClip (0, 4, json::array ({note (60, 0.1, 1)}));
    const auto audio = f.audioClip (0, noise (48000));
    f.setLoop (midi);
    f.setLoop (audio);

    f.fails ("clip.split", {{"clipId", midi}, {"beat", 1}}, "params.clipId");
    f.fails ("clip.split", {{"clipId", audio}, {"beat", 1}}, "params.clipId");
    f.fails ("clip.setOffset", {{"clipId", audio}, {"offset", 1}}, "params.clipId");
    f.fails ("clip.getPeaks", {{"clipId", audio}, {"pointsPerBeat", 4}}, "params.clipId");
    f.fails ("notes.quantize", {{"clipId", midi}, {"grid", 1}}, "params.clipId");
}

TEST_CASE ("T-119 version.diff lists a changed loop", "[clip-loop][versions][diff]")
{
    Fixture f;
    const auto id = f.midiClip (0, 4, json::array ({note (60, 0, 1)}));
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("diff.vibe").getFullPathName().toStdString()}});
    f.run ("version.save", {{"name", "before"}});
    f.setLoop (id);
    const auto changes = f.run ("version.diff", {{"from", "v1"}, {"to", "current"}}).at ("changes");
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].at ("kind") == "clipChanged");
    CHECK (changes[0].at ("property") == "loop");
    CHECK (changes[0].at ("fromText") == "off");
    CHECK (changes[0].at ("toText") == "beats 0 to 4");
}
