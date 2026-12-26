// T-119: clip looping (clip.setLoop); rules in docs/decisions/T-119.md.
// AC1: a looped clip renders the same audio as separate copies, MIDI and audio, without a click at the repeats.
// AC2: notes.update on one note changes every repeat in the render.
// AC3: clip.setLoop, resize, setStart, move and duplicate on looped clips undo exactly and survive save/open and a
//      tempo change.
// Also: switching the loop off, validation, version.diff.
// T-120 (docs/decisions/T-120.md): split (AC1), fades (AC2), version.diff (AC3), setOffset and quantize of looped
// clips, and the cost of many repeats.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <tuple>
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

json note (int pitch, double start, double length)
{
    return json{{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", 100}};
}

/** `count` sixteenths from the clip start that do not touch, each with a pitch of its own. */
json sixteenths (int count)
{
    auto notes = json::array();
    for (int i = 0; i < count; ++i)
        notes.push_back (note (48 + i, 0.25 * i, 0.2));
    return notes;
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

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string audioTrack;
    std::string midiTrack;
    int pumpMs = 50; ///< after each command; less in tests with hundreds of them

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
        pumpMessageLoop (pumpMs);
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

    std::string midiClip (double start, double length, const json& notes, const std::string& track = {})
    {
        const auto id = run ("clip.createMidi",
                             {{"trackId", track.empty() ? midiTrack : track}, {"start", start}, {"length", length}})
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
    juce::AudioBuffer<float> render (double beats) { return render (0, beats); }

    juce::AudioBuffer<float> render (double from, double to, int blockSize = 512)
    {
        const auto beat = 60.0 / run ("transport.get").at ("tempoBpm").get<double>();
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = blockSize;
        options.bitDepth = 32;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            *dispatcher.context().project(),
            {tracktion::TimePosition::fromSeconds (from * beat), tracktion::TimePosition::fromSeconds (to * beat)},
            file, options);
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

    // The same sine, also before and after the clip: the resampler looks two samples across its edges.
    f.run ("clip.delete", {{"clipId", id}});
    const auto sine = f.audioClip (0, vibe::test::sineBuffer (9.0, 440.0, fileRate, 1), fileRate);
    f.run ("clip.setOffset", {{"clipId", sine}, {"offset", 1}});
    f.run ("clip.resize", {{"clipId", sine}, {"length", 16}});
    const auto uninterrupted = f.render (16);
    CHECK (uninterrupted.getMagnitude (0, uninterrupted.getNumSamples()) > 0.4f);
    CHECK (largestDifference (looped, uninterrupted) < 1.0e-4f);
}

TEST_CASE ("T-119 AC1 a resampled audio loop does not drift away from copies", "[clip-loop]")
{
    // One bar at 128 BPM has 82687.5 samples at 44.1 kHz. Repeating a rounded loop would be 15 samples off at the last
    // repeat. At the joins the resampler looks two samples across the edge, at other samples in the two cases: only the
    // inside of each bar is compared.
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
    // One sample of the file is a difference of at most 0.031 here; without the Tracktion patch of T-119 it grows by
    // about 0.016 per repeat. Before the exact resampler (T-121) it was up to 0.034 in every repeat.
    for (int repeat = 0; repeat < repeats; ++repeat)
    {
        CAPTURE (repeat);
        CHECK (difference (repeat) < 1.0e-4f);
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

//======================================================================================================================
TEST_CASE ("T-120 AC1 splitting a looped audio clip leaves the render unchanged", "[clip-loop][split]")
{
    // At 133 BPM the loop has 86616.54 samples, so both parts must count the repeats from the same place.
    const auto tempo = GENERATE (120.0, 133.0);
    const auto start = GENERATE (0.0, 1.3);
    CAPTURE (tempo, start);
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});
    const auto id = f.audioClip (start, noise (static_cast<int> (std::ceil (6.0 * 60.0 / tempo * renderRate))));
    f.setLoop (id, {{"loopStart", 0.7}, {"loopLength", 4}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 30}});
    const auto offset = f.clip (id).at ("loop").at ("offset").get<double>();
    const auto whole = f.render (33);
    REQUIRE (whole.getMagnitude (0, whole.getNumSamples()) > 0.1f);

    // The start of a repeat, the middle of one, and near its edges.
    const auto repeat = start - offset + 12.0;
    for (const auto beat : {repeat, repeat + 1.7, repeat + 0.001, repeat + 3.999})
    {
        CAPTURE (beat);
        const auto result = f.undoable ("clip.split", {{"clipId", id}, {"beat", beat}});
        const auto first = result.at ("first"), second = result.at ("second");
        CHECK (first.at ("loop") == json{{"start", 0.7}, {"length", 4.0}, {"offset", offset}});
        CHECK (second.at ("loop").at ("start") == 0.7);
        CHECK (second.at ("loop").at ("length") == 4.0);
        CHECK (second.at ("loop").at ("offset").get<double>() == Approx (beat - repeat).margin (1.0e-8));
        CHECK (second.at ("offset").get<double>() == Approx (0.7 + beat - repeat).margin (1.0e-8));
        CHECK (second.at ("length").get<double>() == Approx (start + 30.0 - beat).margin (1.0e-8));
        CHECK (largestDifference (whole, f.render (33)) < 1.0e-4f);
        f.run ("edit.undo");
    }

    // Parts of parts, also after save and open.
    auto second = f.run ("clip.split", {{"clipId", id}, {"beat", repeat + 1.7}}).at ("second").at ("id");
    f.run ("clip.split", {{"clipId", second}, {"beat", repeat + 6.31}});
    f.run ("clip.split", {{"clipId", id}, {"beat", repeat - 5.05}});
    f.saveAndOpen();
    CHECK (largestDifference (whole, f.render (33)) < 1.0e-4f);
}

TEST_CASE ("T-120 AC1 splitting a looped MIDI clip leaves the render unchanged", "[clip-loop][split]")
{
    const auto [tempo, bar] = GENERATE (std::pair{240.0, 4.0}, std::pair{233.0, 3.7});
    CAPTURE (tempo, bar);
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});
    const auto id =
        f.midiClip (0, bar, json::array ({note (60, 0, 1), note (64, 1.3, 0.5), note (60, 2.5, bar - 2.5)}));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 6 * bar}});
    const auto whole = f.render (6 * bar + 1);
    REQUIRE (whole.getMagnitude (0, whole.getNumSamples()) > 0.05f);

    // The start of a repeat, between two notes, and at the start of a note inside a repeat.
    for (const auto beat : {2 * bar, 2 * bar + 1.1, 3 * bar + 1.3})
    {
        CAPTURE (beat);
        const auto result = f.undoable ("clip.split", {{"clipId", id}, {"beat", beat}});
        const auto first = result.at ("first"), second = result.at ("second");
        CHECK (first.at ("id") == id);
        CHECK (first.at ("noteCount") == 3);
        CHECK (second.at ("noteCount") == 3); // both parts keep all notes of the loop
        CHECK (first.at ("loop") == json{{"start", 0.0}, {"length", bar}, {"offset", 0.0}});
        CHECK (second.at ("loop").at ("length") == bar);
        CHECK (second.at ("loop").at ("offset").get<double>() == Approx (std::fmod (beat, bar)).margin (1.0e-8));
        CHECK (f.notes (second.at ("id").get<std::string>()) == f.notes (id));
        CHECK (largestDifference (whole, f.render (6 * bar + 1)) < 1.0e-4f);
        f.run ("edit.undo");
    }

    auto second = f.run ("clip.split", {{"clipId", id}, {"beat", 2 * bar + 1.1}}).at ("second").at ("id");
    f.run ("clip.split", {{"clipId", second}, {"beat", 4 * bar}});
    f.saveAndOpen();
    CHECK (largestDifference (whole, f.render (6 * bar + 1)) < 1.0e-4f);
}

// At these tempos sixteenths are whole samples, and many of them begin exactly where a block does. The time of a note
// in a later repeat is a sum that can be a rounding step off: the note may be neither lost nor started twice.
TEST_CASE ("T-120 AC1 splits at many places lose no note at a block edge", "[clip-loop][split]")
{
    const auto tempo = GENERATE (90.0, 125.0, 144.0);
    CAPTURE (tempo);
    Fixture f;
    f.pumpMs = 2;
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});
    const auto id = f.midiClip (0, 4, sixteenths (16));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 32}});
    const auto whole = f.render (33);
    REQUIRE (whole.getMagnitude (0, whole.getNumSamples()) > 0.05f);

    // Whole beats, sixteenths and places between two notes.
    for (const auto beat : {1.0, 2.0, 5.0, 6.0, 7.0, 11.0, 5.25, 13.5, 17.23})
    {
        CAPTURE (beat);
        f.run ("clip.split", {{"clipId", id}, {"beat", beat}});
        CHECK (largestDifference (whole, f.render (33)) < 1.0e-4f);
        f.run ("edit.undo");
    }
}

TEST_CASE ("T-120 a render that starts on a note in a later repeat plays it once", "[clip-loop]")
{
    const auto tempo = GENERATE (90.0, 125.0, 140.0, 150.0);
    const auto loopOffset = GENERATE (0, 1); // beats
    CAPTURE (tempo, loopOffset);
    Fixture f;
    f.pumpMs = 2;
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});
    const auto id = f.midiClip (0, 4, sixteenths (16));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 20}});
    if (loopOffset > 0)
        f.run ("clip.setStart", {{"clipId", id}, {"start", loopOffset}});
    const std::vector<double> places{5.25, 7.75, 10.5, 11.0, 14.5};
    std::vector<juce::AudioBuffer<float>> looped;
    for (const auto from : places)
        looped.push_back (f.render (from, from + 0.5));

    f.run ("clip.delete", {{"clipId", id}});
    auto written = json::array();
    for (int i = 4 * loopOffset; i < 80; ++i)
        written.push_back (note (48 + i % 16, 0.25 * i - loopOffset, 0.2));
    f.midiClip (loopOffset, 20 - loopOffset, written);
    for (std::size_t i = 0; i < places.size(); ++i)
    {
        CAPTURE (places[i]);
        const auto expected = f.render (places[i], places[i] + 0.5);
        CHECK (expected.getMagnitude (0, expected.getNumSamples()) > 0.05f);
        CHECK (largestDifference (looped[i], expected) < 1.0e-4f);
    }
}

TEST_CASE ("T-120 random looped MIDI clips render like their notes written out", "[clip-loop][random]")
{
    // Every render waits half a second before it starts, so few renders do the work of many: each song has three looped
    // clips on the left and the same notes written out on the right. Those are in one clip from the start of the song:
    // Tracktion's MidiNode starts notes twice in a block that begins just after a clip.
    Fixture f;
    f.pumpMs = 2;
    f.run ("mixer.setPan", {{"trackId", f.midiTrack}, {"pan", -1}});
    const auto writtenTrack = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    f.run ("device.addInstrument", {{"trackId", writtenTrack}});
    f.run ("mixer.setPan", {{"trackId", writtenTrack}, {"pan", 1}});

    juce::Random random (120);
    const auto pick = [&] (const std::vector<double>& values)
    { return values[static_cast<std::size_t> (random.nextInt (static_cast<int> (values.size())))]; };
    const std::vector<double> tempos{73, 90, 100, 110, 125, 133, 140, 144, 150, 174};
    const std::vector<int> blockSizes{64, 100, 256, 480, 512, 1024};
    for (std::size_t song = 0; song < tempos.size(); ++song)
    {
        const auto blockSize = blockSizes[song % blockSizes.size()];
        CAPTURE (tempos[song], blockSize);
        f.run ("transport.setTempo", {{"tempoBpm", tempos[song]}});

        std::vector<std::string> clips;
        auto written = json::array();
        std::string description;
        double from = 0.0, end = 4.0;
        for (int number = 0; number < 3; ++number)
        {
            const auto loopLength = pick ({1, 1.5, 2, 2.75, 3, 4});
            const auto clipStart = end + 0.25 * random.nextInt (4);
            const auto clipLength = 6.0 + 0.25 * random.nextInt (24);
            const auto offset = 0.25 * random.nextInt (static_cast<int> (loopLength * 4));
            if (number == 0) // the render starts inside the first clip and before the others
                from = clipStart + 0.25 * random.nextInt (20);
            end = clipStart + clipLength;
            description +=
                json{{"start", clipStart}, {"length", clipLength}, {"loop", loopLength}, {"offset", offset}}.dump();

            // A random choice of the sixteenths in the loop; some notes are held over others and over the edges.
            auto notes = json::array();
            for (int place = 0; place < static_cast<int> (loopLength * 4); ++place)
            {
                if (place > 0 && random.nextInt (3) == 0)
                    continue;
                const auto length = random.nextInt (4) == 0 ? 0.95 : 0.2;
                notes.push_back (note (48 + place, 0.25 * place, length));
                for (int repeat = 0; repeat * loopLength - offset < clipLength; ++repeat)
                    if (const auto start = repeat * loopLength - offset + 0.25 * place;
                        start >= 0.0 && start < clipLength)
                        written.push_back (note (48 + place, clipStart + start,
                                                 std::min ({length, loopLength - 0.25 * place, clipLength - start})));
            }
            const auto id = f.midiClip (clipStart, loopLength, notes);
            f.setLoop (id, {{"loopStart", 0}, {"loopLength", loopLength}});
            f.run ("clip.resize", {{"clipId", id}, {"length", offset + clipLength}});
            if (offset > 0.0)
            {
                f.run ("clip.setStart", {{"clipId", id}, {"start", clipStart + offset}});
                f.run ("clip.move", {{"clipId", id}, {"start", clipStart}});
            }
            clips.push_back (id);
        }
        clips.push_back (f.midiClip (0, end, written, writtenTrack));
        CAPTURE (from, description);
        const auto rendered = f.render (from, end + 0.5, blockSize);
        CHECK (rendered.getMagnitude (1, 0, rendered.getNumSamples()) > 0.05f);
        float largest = 0.0f;
        for (int i = 0; i < rendered.getNumSamples(); ++i)
            largest = std::max (largest, std::abs (rendered.getSample (0, i) - rendered.getSample (1, i)));
        CHECK (largest < 1.0e-4f);
        for (const auto& id : clips)
            f.run ("clip.delete", {{"clipId", id}});
    }
}

// As in Ableton Live (ADR T-120-1).
TEST_CASE ("T-120 AC1 a note held across the cut ends there and is silent until the loop comes round to it",
           "[clip-loop][split]")
{
    const bool trim = GENERATE (false, true); // the left edge moved into the notes instead
    CAPTURE (trim);
    constexpr double tempo = 125.0;
    Fixture f;
    f.pumpMs = 2;
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});

    // A 4-beat loop over 12 beats, cut at beat 5. Two notes sound there: 60 to beat 6, 67 to beat 7.5.
    const auto held = json::array ({note (60, 0, 2), note (67, 0.5, 3)});
    const auto others = json::array ({note (64, 1, 0.5), note (72, 1.5, 0.25), note (76, 3.5, 0.4)});
    const auto cutLoop = [&] (const json& notes)
    {
        const auto id = f.midiClip (0, 4, notes);
        f.setLoop (id);
        f.run ("clip.resize", {{"clipId", id}, {"length", 12}});
        if (trim)
        {
            f.run ("clip.setStart", {{"clipId", id}, {"start", 5}});
            return std::vector{id};
        }
        const auto second = f.run ("clip.split", {{"clipId", id}, {"beat", 5}}).at ("second").at ("id");
        CHECK (f.notes (second.get<std::string>()) == f.notes (id)); // it still has the held notes
        return std::vector{id, second.get<std::string>()};
    };
    const auto remove = [&] (const std::vector<std::string>& clips)
    {
        for (const auto& id : clips)
            f.run ("clip.delete", {{"clipId", id}});
    };
    const auto level = [&] (const juce::AudioBuffer<float>& buffer, double from, double to)
    {
        const auto sample = [&] (double beat) { return static_cast<int> (beat * 60.0 / tempo * renderRate); };
        return buffer.getMagnitude (sample (from), sample (to) - sample (from));
    };

    // The held notes alone: silent in the first pass (after the release of the first part), sounding in the second.
    const auto heldClips = cutLoop (held);
    const auto alone = f.render (12);
    if (!trim)
        CHECK (level (alone, 4.5, 4.9) > 0.05f);
    CHECK (level (alone, 7, 8) < 1.0e-4f);
    CHECK (level (alone, 8, 8.5) > 0.05f);
    remove (heldClips);

    // With other notes, from the start and from places in the first and in the second pass.
    auto notes = held;
    notes.insert (notes.end(), others.begin(), others.end());
    const auto clips = cutLoop (notes);
    const std::vector<double> places{0, 5, 6.5, 8, 9};
    std::vector<juce::AudioBuffer<float>> looped;
    for (const auto from : places)
        looped.push_back (f.render (from, 12.5));
    remove (clips);

    auto written = json::array();
    for (const auto& n : notes)
        for (int repeat = 0; repeat < 3; ++repeat)
        {
            const auto start = n.at ("start").get<double>() + 4 * repeat;
            const auto end = start + n.at ("length").get<double>();
            if (start >= 5.0)
                written.push_back (note (n.at ("pitch"), start, end - start));
            else if (!trim)
                written.push_back (note (n.at ("pitch"), start, std::min (end, 5.0) - start));
        }
    f.midiClip (0, 12, written);
    for (std::size_t i = 0; i < places.size(); ++i)
    {
        CAPTURE (places[i]);
        const auto expected = f.render (places[i], 12.5);
        CHECK (expected.getMagnitude (0, expected.getNumSamples()) > 0.05f);
        CHECK (largestDifference (looped[i], expected) < 1.0e-4f);
    }
}

// Tracktion's MidiNode starts such a note twice (written out, the level is 5 dB higher).
TEST_CASE ("T-120 a block that begins just after a looped clip does not start its first note again", "[clip-loop]")
{
    Fixture f; // 120 BPM: 24000 samples per beat
    const auto id = f.midiClip (0, 1, json::array ({note (60, 0, 0.5)}));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 2}});
    const auto expected = f.render (0, 0.4);
    REQUIRE (expected.getMagnitude (0, expected.getNumSamples()) > 0.05f);

    constexpr int blockEdge = 100 * 512; // sample
    for (const auto secondsAfterClip : {0.0, 1.0e-6, 5.0e-6, 9.0e-6})
    {
        CAPTURE (secondsAfterClip);
        f.run ("clip.move", {{"clipId", id}, {"start", 2.0 * (blockEdge / renderRate - secondsAfterClip)}});
        const auto rendered = f.render (0, 3);
        float largest = 0.0f;
        for (int i = 0; i < expected.getNumSamples(); ++i)
            largest = std::max (largest, std::abs (rendered.getSample (0, blockEdge + i) - expected.getSample (0, i)));
        CHECK (largest < 1.0e-3f);
    }
}

TEST_CASE ("T-120 AC1 clip.split of a looped clip refuses positions outside the clip", "[clip-loop][split]")
{
    Fixture f;
    const auto id = f.midiClip (2, 4, json::array ({note (60, 0, 1)}));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 10}});
    for (const auto beat : {1.0, 2.0, 12.0, 13.0})
        f.fails ("clip.split", {{"clipId", id}, {"beat", beat}}, "params.beat");
}

TEST_CASE ("T-120 AC2 fades apply to the looped clip, not to each repeat", "[clip-loop][fades]")
{
    Fixture f;
    // A level of 0.5 for 1 beat (24000 samples), looped over 8 beats.
    juce::AudioBuffer<float> level (1, 24000);
    std::fill_n (level.getWritePointer (0), 24000, 0.5f);
    const auto id = f.audioClip (0, level);
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 8}});
    // The fades are longer than a repeat.
    f.undoable ("clip.setFades", {{"clipId", id}, {"fadeIn", 2}, {"fadeOut", 3}});

    const auto check = [&]
    {
        const auto rendered = f.render (8);
        float largest = 0.0f;
        for (int i = 0; i < 8 * 24000; ++i)
        {
            const auto beat = i / 24000.0;
            const auto gain = std::min ({1.0, beat / 2.0, (8.0 - beat) / 3.0});
            largest = std::max (largest, std::abs (rendered.getSample (0, i) - static_cast<float> (0.5 * gain)));
        }
        CHECK (largest < 1.0e-3f);
    };
    check();

    // Split where no fade is: each part keeps its own fade and there is none at the cut.
    const auto parts = f.run ("clip.split", {{"clipId", id}, {"beat", 3.4}});
    CHECK (parts.at ("first").at ("fadeIn") == 2.0);
    CHECK (parts.at ("first").at ("fadeOut") == 0.0);
    CHECK (parts.at ("second").at ("fadeIn") == 0.0);
    CHECK (parts.at ("second").at ("fadeOut") == 3.0);
    check();
}

TEST_CASE ("T-120 AC3 version.diff reports a changed loop", "[clip-loop][versions][diff]")
{
    const bool audio = GENERATE (false, true);
    CAPTURE (audio);
    Fixture f;
    const auto id = audio ? f.audioClip (0, noise (96000)) : f.midiClip (0, 4, json::array ({note (60, 0, 1)}));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 16}});
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("diff.vibe").getFullPathName().toStdString()}});

    /** The change of property "loop" since now that `change` makes; the project is then as before. */
    const auto loopChange = [&] (const std::string& name, std::string_view method, const json& params)
    {
        const auto from = f.run ("version.save", {{"name", name}}).at ("version").at ("id");
        f.run (method, params);
        const auto changes = f.run ("version.diff", {{"from", from}, {"to", "current"}}).at ("changes");
        f.run ("edit.undo");
        for (const auto& change : changes)
            if (change.value ("property", "") == "loop")
            {
                CHECK (change.at ("kind") == "clipChanged");
                CHECK (change.at ("clipId") == id);
                return change.at ("fromText").get<std::string>() + " -> " + change.at ("toText").get<std::string>();
            }
        return std::string ("none");
    };
    const json loop{{"clipId", id}, {"enabled", true}};
    auto length = loop, start = loop, off = loop;
    length["loopLength"] = 2;
    start["loopStart"] = 1;
    off["enabled"] = false;
    CHECK (loopChange ("a", "clip.setLoop", length) == "beats 0 to 4 -> beats 0 to 2");
    CHECK (loopChange ("b", "clip.setLoop", start) == "beats 0 to 4 -> beats 1 to 5 (clip starts 3 beats into it)");
    CHECK (loopChange ("c", "clip.setLoop", off) == "beats 0 to 4 -> off");
    CHECK (loopChange ("d", "clip.setStart", {{"clipId", id}, {"start", 5.5}}) ==
           "beats 0 to 4 -> beats 0 to 4 (clip starts 1.5 beats into it)");
    CHECK (loopChange ("e", "clip.split", {{"clipId", id}, {"beat", 6}}) == "none"); // the first part loops as before
    CHECK (loopChange ("f", "clip.resize", {{"clipId", id}, {"length", 9}}) == "none");
}

TEST_CASE ("T-120 clip.setOffset of a looped clip changes where in the loop it starts", "[clip-loop]")
{
    Fixture f;
    const auto source = noise (96000); // 4 beats
    const auto id = f.audioClip (0, source);
    f.setLoop (id, {{"loopStart", 1}, {"loopLength", 2}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 9}});

    const auto clip = f.undoable ("clip.setOffset", {{"clipId", id}, {"offset", 2.5}}).at ("clip");
    CHECK (clip.at ("offset") == 2.5);
    CHECK (clip.at ("loop") == json{{"start", 1.0}, {"length", 2.0}, {"offset", 1.5}});
    CHECK (clip.at ("length") == 9.0);
    const auto rendered = f.render (9);
    float largest = 0.0f;
    for (int i = 0; i < 9 * 24000; ++i)
        largest = std::max (largest,
                            std::abs (rendered.getSample (0, i) - source.getSample (0, 24000 + (i + 36000) % 48000)));
    CHECK (largest < 1.0e-4f);

    const auto steps = f.undoSteps();
    f.run ("clip.setOffset", {{"clipId", id}, {"offset", 2.5}});
    CHECK (f.undoSteps() == steps);
    f.fails ("clip.setOffset", {{"clipId", id}, {"offset", 0.9}}, "params.offset");
    f.fails ("clip.setOffset", {{"clipId", id}, {"offset", 3}}, "params.offset");
    CHECK (f.run ("clip.setOffset", {{"clipId", id}, {"offset", 1}}).at ("clip").at ("loop").at ("offset") == 0.0);
}

TEST_CASE ("T-120 notes.quantize of a looped clip", "[clip-loop][quantize]")
{
    Fixture f;
    const auto starts = [&] (const std::string& id)
    {
        std::map<std::string, double> result;
        for (const auto& n : f.notes (id))
            result[n.at ("id").get<std::string>()] = n.at ("start").get<double>();
        return result;
    };
    using Starts = std::map<std::string, double>;

    SECTION ("the notes that start in the loop snap to the song's grid; over the loop end they go to its start")
    {
        const auto id = f.midiClip (0, 12,
                                    json::array ({note (60, 1.1, 1), note (60, 3.9, 0.5), note (62, 4.1, 0.5),
                                                  note (64, 6.4, 0.5), note (65, 7.8, 1), note (67, 8.1, 1)}));
        f.setLoop (id, {{"loopStart", 4}, {"loopLength", 4}});
        const auto result = f.undoable ("notes.quantize", {{"clipId", id}, {"grid", 1}});
        CHECK (result.at ("notes").size() == 3);
        // n1, n2 and n6 are outside the loop: not touched, so none becomes audible. n5 would land on the loop end,
        // where nobody would hear it; the next repeat starts there.
        CHECK (starts (id) == Starts{{"n1", 1.1}, {"n2", 3.9}, {"n3", 4}, {"n4", 6}, {"n5", 4}, {"n6", 8.1}});
        // Named notes are quantized wherever they are.
        f.run ("notes.quantize", {{"clipId", id}, {"grid", 1}, {"noteIds", json::array ({"n1", "n6"})}});
        CHECK (starts (id) == Starts{{"n1", 1}, {"n2", 3.9}, {"n3", 4}, {"n4", 6}, {"n5", 4}, {"n6", 8}});
    }
    SECTION ("half strength stays inside the loop")
    {
        const auto id = f.midiClip (0, 4, json::array ({note (60, 3.8, 0.2)}));
        f.setLoop (id);
        f.run ("notes.quantize", {{"clipId", id}, {"grid", 1}, {"strength", 0.5}});
        CHECK (starts (id) == Starts{{"n1", 3.9}});
    }
    SECTION ("the grid is the one the first repeat is heard on")
    {
        // The clip starts 0.5 beats into the loop at beat 4.75, so the first repeat begins at 4.25: song beats 5, 6,
        // ... are content beats 0.75, 1.75, ...
        const auto id = f.midiClip (4.25, 4, json::array ({note (60, 0.1, 0.5), note (62, 1.6, 0.5)}));
        f.setLoop (id);
        f.run ("clip.setStart", {{"clipId", id}, {"start", 4.75}});
        f.run ("notes.quantize", {{"clipId", id}, {"grid", 1}});
        CHECK (starts (id) == Starts{{"n1", 0.0}, {"n2", 1.75}}); // n1: never before the loop start
    }
    SECTION ("every repeat plays the quantized notes")
    {
        f.run ("transport.setTempo", {{"tempoBpm", 240}});
        const auto id = f.midiClip (0, 4, json::array ({note (60, 0.1, 0.5), note (64, 2.2, 0.5)}));
        f.setLoop (id);
        f.run ("clip.resize", {{"clipId", id}, {"length", 12}});
        f.run ("notes.quantize", {{"clipId", id}, {"grid", 1}});
        const auto looped = f.render (12);
        f.run ("clip.delete", {{"clipId", id}});
        auto straight = json::array();
        for (int bar = 0; bar < 3; ++bar)
        {
            straight.push_back (note (60, 4 * bar, 0.5));
            straight.push_back (note (64, 4 * bar + 2, 0.5));
        }
        f.midiClip (0, 12, straight);
        CHECK (largestDifference (looped, f.render (12)) < 1.0e-4f);
    }
}

TEST_CASE ("T-120 a render that starts in the middle of a repeat plays what is heard there", "[clip-loop]")
{
    Fixture f;
    f.run ("transport.setTempo", {{"tempoBpm", 233}});
    // From 2.2 to 3.7 a note sounds that began at 2; the one at 3 runs past the loop end.
    const auto id = f.midiClip (1.5, 3.7, json::array ({note (60, 0, 1), note (64, 2, 1.7), note (67, 3, 2)}));
    f.setLoop (id);
    f.run ("clip.resize", {{"clipId", id}, {"length", 13.6}});
    f.run ("clip.setStart", {{"clipId", id}, {"start", 4}}); // both edges cut a note; the left one silences it
    const std::vector<double> places{0.0, 3.9, 4.0, 4.4, 5.1, 7.6, 8.9, 9.0, 13.2, 14.4, 14.8};
    std::vector<juce::AudioBuffer<float>> looped;
    for (const auto from : places)
        looped.push_back (f.render (from, 16));

    // The same written out: repeats begin at 1.5 + 3.7 k, the clip is [4, 15.1).
    f.run ("clip.delete", {{"clipId", id}});
    auto written = json::array();
    for (int k = 0; k < 4; ++k)
        for (const auto& [pitch, start, end] : {std::tuple{60, 0.0, 1.0}, {64, 2.0, 3.7}, {67, 3.0, 3.7}})
        {
            const auto from = 1.5 + 3.7 * k + start, to = std::min (15.1, 1.5 + 3.7 * k + end);
            if (from >= 4.0 && to - from > 0.001)
                written.push_back (note (pitch, from - 4.0, to - from));
        }
    f.midiClip (4, 11.1, written);
    for (std::size_t i = 0; i < places.size(); ++i)
    {
        CAPTURE (places[i]);
        CHECK (looped[i].getMagnitude (0, looped[i].getNumSamples()) > 0.01f);
        CHECK (largestDifference (looped[i], f.render (places[i], 16)) < 1.0e-4f);
    }
}

TEST_CASE ("T-120 millions of repeats cost no more than a few", "[clip-loop][many-repeats]")
{
    // One note in the shortest loop over the longest project (48 hours): 5.5 million repeats. Written out for playback
    // they took 33 s and 4.3 GB.
    Fixture f;
    const auto id = f.midiClip (0, 0.0625, json::array ({note (60, 0, 0.03)}));
    f.setLoop (id);
    const auto started = std::chrono::steady_clock::now();
    f.run ("clip.resize", {{"clipId", id}, {"length", 345600}});
    const auto atStart = f.render (0, 2);
    const auto atEnd = f.render (345598, 345600);
    const auto seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - started).count();
    std::cout << "T-120 many repeats: " << seconds << " s\n";
    CHECK (seconds < 10.0);
    CHECK (atStart.getMagnitude (0, atStart.getNumSamples()) > 0.05f);
    CHECK (atEnd.getMagnitude (0, atEnd.getNumSamples()) > 0.05f);
}
