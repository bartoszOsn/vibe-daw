// T-121: joining clips (clip.join); rules in docs/decisions/T-121.md.
// AC1: joining MIDI clips with a gap, a looped clip and a muted clip leaves the render unchanged.
// AC2: joining audio clips with different files, gains, fades and a gap leaves the render unchanged within 1e-4.
// AC3: one undo restores the original clips with their ids; invalid sets of clips fail and change nothing.
// Also: parts of one recording joined without a new file, warp and pitch, limits, edit.batch, and what other clients
//       notice of a long join.

#include "support/AudioFixtures.h"
#include "support/ResponsivenessRig.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/Paths.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ClipJoin.h"
#include "vibe/model/StretchedAudio.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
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
    int where = 0;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            if (const auto difference = std::abs (a.getSample (ch, i) - b.getSample (ch, i)); difference > largest)
            {
                largest = difference;
                where = i;
            }
    UNSCOPED_INFO ("largest difference " << largest << " at sample " << where);
    return largest;
}

json note (int pitch, double start, double length)
{
    return json{{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", 100}};
}

json mutedNote (int pitch, double start, double length)
{
    auto result = note (pitch, start, length);
    result["muted"] = true;
    return result;
}

/** Deterministic noise: a sample that is wrong or in the wrong place shows as a large difference. */
juce::AudioBuffer<float> noise (int seed, double seconds, double rate, int channels)
{
    juce::Random random (seed);
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (seconds * rate));
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample (ch, i, random.nextFloat() * 0.8f - 0.4f);
    return buffer;
}

juce::AudioBuffer<float> sine (double frequency, double seconds, double rate)
{
    juce::AudioBuffer<float> buffer (1, static_cast<int> (seconds * rate));
    for (int i = 0; i < buffer.getNumSamples(); ++i)
        buffer.setSample (
            0, i, 0.3f * static_cast<float> (std::sin (juce::MathConstants<double>::twoPi * frequency * i / rate)));
    return buffer;
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string audioTrack;
    std::string midiTrack;
    int files = 0;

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
        pumpMessageLoop (20);
        return result.value();
    }

    /** Runs a command that must fail and change nothing. Returns the error's data. */
    json fails (std::string_view method, const json& params, ErrorCode code)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        pumpMessageLoop (20);
        CHECK (snapshot() == before);
        CHECK (undoSteps() == steps);
        return result.error().data;
    }

    std::string createTrack (const std::string& kind)
    {
        return run ("track.create", {{"kind", kind}}).at ("track").at ("id").get<std::string>();
    }

    void tempo (double bpm) { run ("transport.setTempo", {{"tempoBpm", bpm}}); }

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

    /** `length` 0: the whole file. */
    std::string audioClip (double start, double length, const juce::AudioBuffer<float>& buffer, double rate = 48000.0)
    {
        const auto file = testEngine.tempDir().file ("source" + juce::String (++files) + ".wav");
        REQUIRE (vibe::test::writeWav (file, buffer, rate, 24));
        const auto id =
            run ("clip.importAudio",
                 {{"trackId", audioTrack}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
                .at ("clip")
                .at ("id")
                .get<std::string>();
        if (length > 0.0)
            run ("clip.resize", {{"clipId", id}, {"length", length}});
        return id;
    }

    json join (const std::vector<std::string>& ids) { return undoable ("clip.join", {{"clipIds", ids}}).at ("clip"); }

    json clips (const std::string& track)
    {
        const auto project = run ("project.get");
        for (const auto& t : project.at ("tracks"))
            if (t.at ("id") == track)
                return t.at ("clips");
        FAIL ("track not found");
        return {};
    }

    json notes (const std::string& id) { return run ("notes.list", {{"clipId", id}}).at ("notes"); }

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

    int storedFiles()
    {
        return dispatcher.context().project()->audioRoot().getChildFile ("audio").getNumberOfChildFiles (
            juce::File::findFiles);
    }

    /** Runs the command as one undo step and checks that undo and redo restore the project exactly. */
    json undoable (std::string_view method, const json& params)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        auto result = run (method, params);
        const auto after = snapshot();
        CHECK (after != before);
        CHECK (undoSteps() == steps + 1);
        run ("edit.undo");
        CHECK (snapshot() == before);
        run ("edit.redo");
        CHECK (snapshot() == after);
        return result;
    }

    juce::AudioBuffer<float> render (double beats, double rate = 48000.0, double from = 0.0)
    {
        const auto beat = 60.0 / run ("transport.get").at ("tempoBpm").get<double>();
        vibe::RenderOptions options;
        options.sampleRate = rate;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            *dispatcher.context().project(),
            {tracktion::TimePosition::fromSeconds (from * beat), tracktion::TimePosition::fromSeconds (beats * beat)},
            file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        return readFile (file);
    }

    /** Joins the clips and returns the largest change of the render. */
    float changeByJoining (const std::vector<std::string>& ids, double beats, double rate = 48000.0)
    {
        const auto before = render (beats, rate);
        CHECK (before.getMagnitude (0, before.getNumSamples()) > 0.02f);
        join (ids);
        return largestDifference (before, render (beats, rate));
    }
};

std::string idOf (const json& clip)
{
    return clip.at ("id").get<std::string>();
}
} // namespace

TEST_CASE ("T-121 AC1 joining MIDI clips with a gap, a looped and a muted clip leaves the render unchanged",
           "[clip-join]")
{
    // At 133 BPM beats are no whole samples; 3.7 is no binary fraction.
    const auto [tempo, bar] = GENERATE (std::pair{120.0, 4.0}, std::pair{133.0, 3.7});
    CAPTURE (tempo, bar);
    Fixture f;
    f.tempo (tempo);
    // The last note runs past the clip's end, one lies behind it.
    const auto first = f.midiClip (1, 8, json::array ({note (60, 0, 1), note (64, 1.3, 0.5), note (67, 2, 3)}));
    f.run ("notes.add", {{"clipId", first}, {"notes", json::array ({note (72, 5, 1)})}});
    f.run ("clip.resize", {{"clipId", first}, {"length", 3}});
    // A gap of 2 beats. Notes touch at every repeat, one is cut at the loop end; the clip ends within a repeat.
    const auto looped = f.midiClip (
        6, bar, json::array ({note (60, 0, 1), note (64, 1.3, 0.5), note (60, 2.5, bar - 2.5), note (67, 3, 2)}));
    f.run ("clip.setLoop", {{"clipId", looped}, {"enabled", true}});
    f.run ("clip.resize", {{"clipId", looped}, {"length", 2.6 * bar}});
    const auto mutedStart = 6 + 2.6 * bar;
    const auto muted = f.midiClip (mutedStart, 2, json::array ({note (48, 0, 2)}));
    f.run ("clip.update", {{"clipId", muted}, {"muted", true}});
    const auto last = f.midiClip (mutedStart + 2, 2, json::array ({note (62, 0.25, 0.5), mutedNote (65, 1, 0.5)}));

    const auto before = f.render (24);
    CHECK (before.getMagnitude (0, before.getNumSamples()) > 0.05f);
    const auto joined = f.join ({last, first, muted, looped});
    CHECK (largestDifference (before, f.render (24)) < 1.0e-4f);

    CHECK (f.clips (f.midiTrack).size() == 1);
    CHECK (joined.at ("start") == 1);
    CHECK (joined.at ("length").get<double>() == Approx (mutedStart + 4 - 1));
    CHECK (joined.at ("muted") == false);
    CHECK_FALSE (joined.contains ("loop"));
    // Nothing that was silent comes back when the clip is made longer.
    const auto notes = f.notes (idOf (joined));
    for (const auto& n : notes)
    {
        CHECK (n.at ("pitch") != 72);
        CHECK (n.at ("pitch") != 48);
    }
    CHECK (notes.at (0).at ("id") == "n1");
}

TEST_CASE ("T-121 AC1 a note held into a looped clip's start stays silent in the first pass only", "[clip-join]")
{
    Fixture f;
    const auto looped = f.midiClip (0, 4, json::array ({note (60, 0, 3), note (67, 3, 0.5)}));
    f.run ("clip.setLoop", {{"clipId", looped}, {"enabled", true}});
    f.run ("clip.resize", {{"clipId", looped}, {"length", 12}});
    f.run ("clip.setStart", {{"clipId", looped}, {"start", 1}}); // inside the note
    const auto other = f.midiClip (12, 2, json::array ({note (62, 0, 1)}));

    const auto before = f.render (16);
    const auto joined = f.join ({looped, other});
    CHECK (largestDifference (before, f.render (16)) < 1.0e-4f);
    std::vector<double> starts;
    for (const auto& n : f.notes (idOf (joined)))
        if (n.at ("pitch") == 60)
            starts.push_back (n.at ("start").get<double>());
    CHECK (starts == std::vector<double>{3.0, 7.0}); // from the clip start at beat 1
}

TEST_CASE ("T-121 AC1 overlapping, equal and muted notes of a loop render the same after the join", "[clip-join]")
{
    Fixture f;
    const auto looped = f.midiClip (0, 4,
                                    json::array ({note (60, 0, 2), note (60, 1, 0.5), mutedNote (60, 1.75, 1),
                                                  note (64, 0.5, 3), mutedNote (65, 0, 4), note (67, 2, 1)}));
    f.run ("clip.setLoop", {{"clipId", looped}, {"enabled", true}, {"loopLength", 3}});
    f.run ("clip.resize", {{"clipId", looped}, {"length", 10.5}});
    const auto other = f.midiClip (11, 1, json::array ({note (62, 0, 1)}));
    CHECK (f.changeByJoining ({looped, other}, 14) < 1.0e-4f);
}

TEST_CASE ("T-121 AC1 muted clips joined with each other keep their content and stay muted", "[clip-join]")
{
    Fixture f;
    const auto a = f.midiClip (0, 2, json::array ({note (60, 0, 1)}));
    const auto b = f.midiClip (3, 2, json::array ({note (64, 0.5, 1)}));
    for (const auto& id : {a, b})
        f.run ("clip.update", {{"clipId", id}, {"muted", true}});
    f.run ("clip.update", {{"clipId", a}, {"name", "Intro"}, {"color", "#FF8000"}});
    const auto joined = f.join ({b, a});
    CHECK (joined.at ("muted") == true);
    CHECK (joined.at ("name") == "Intro");
    CHECK (joined.at ("color") == "#FF8000");
    const auto notes = f.notes (idOf (joined));
    REQUIRE (notes.size() == 2);
    CHECK (notes.at (1).at ("start") == 3.5);
}

TEST_CASE ("T-121 joining an extreme loop fails with limit_exceeded, quickly", "[clip-join]")
{
    Fixture f;
    const auto looped = f.midiClip (0, 1, json::array ({note (60, 0, 0.01)}));
    f.run ("clip.setLoop", {{"clipId", looped}, {"enabled", true}, {"loopLength", 0.0625}});
    f.run ("clip.resize", {{"clipId", looped}, {"length", 100000}});
    const auto other = f.midiClip (100000, 1, json::array ({note (60, 0, 1)}));
    const auto started = std::chrono::steady_clock::now();
    const auto data = f.fails ("clip.join", {{"clipIds", {looped, other}}}, ErrorCode::limitExceeded);
    CHECK (std::chrono::steady_clock::now() - started < std::chrono::seconds (10));
    CHECK (data == json{{"what", "notes"}, {"limit", 20000}});

    // The same loop without a note has nothing to write.
    f.run ("notes.remove", {{"clipId", looped}, {"noteIds", {"n1"}}});
    CHECK (f.notes (idOf (f.join ({looped, other}))).size() == 1);
}

TEST_CASE ("T-121 AC2 joining audio clips with different files, gains, fades and a gap leaves the render unchanged",
           "[clip-join]")
{
    // 96 BPM at 44.1 kHz: every odd beat starts exactly between two samples.
    const auto [tempo, rate] = GENERATE (std::pair{120.0, 48000.0}, std::pair{133.0, 48000.0}, std::pair{96.0, 44100.0},
                                         std::pair{127.3, 96000.0});
    CAPTURE (tempo, rate);
    Fixture f;
    f.tempo (tempo);
    const auto a = f.audioClip (1, 3, noise (1, 3.0, rate, 1), rate);
    f.run ("clip.setGain", {{"clipId", a}, {"gainDb", -7.5}});
    f.run ("clip.setFades", {{"clipId", a}, {"fadeIn", 0.7}, {"fadeOut", 1.1}});
    const auto b = f.audioClip (4, 2, noise (2, 3.0, rate, 2), rate); // right after the first
    f.run ("clip.setGain", {{"clipId", b}, {"gainDb", 3}});
    f.run ("clip.setOffset", {{"clipId", b}, {"offset", 0.37}});
    const auto c = f.audioClip (7.3, 1, noise (3, 1.0, rate, 2), rate); // after a gap, looped
    f.run ("clip.setLoop", {{"clipId", c}, {"enabled", true}, {"loopLength", 0.8}});
    f.run ("clip.resize", {{"clipId", c}, {"length", 3.1}});
    f.run ("clip.setFades", {{"clipId", c}, {"fadeIn", 0.2}, {"fadeOut", 0.5}});
    const auto muted = f.audioClip (10.5, 1, noise (4, 1.0, rate, 1), rate);
    f.run ("clip.update", {{"clipId", muted}, {"muted", true}});

    const auto before = f.render (13, rate);
    CHECK (before.getMagnitude (0, before.getNumSamples()) > 0.1f);
    const auto files = f.storedFiles();
    const auto joined = f.join ({c, a, b, muted});
    CHECK (largestDifference (before, f.render (13, rate)) < 1.0e-4f);

    CHECK (f.clips (f.audioTrack).size() == 1);
    CHECK (f.storedFiles() == files + 1); // the temporary file is gone
    CHECK (joined.at ("start") == 1);
    CHECK (joined.at ("length").get<double>() == Approx (10.5));
    CHECK (joined.at ("gainDb") == 0);
    CHECK (joined.at ("fadeIn") == 0);
    CHECK (joined.at ("fadeOut") == 0);

    // The new file belongs to the project.
    const auto folder = f.testEngine.tempDir().file ("join.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.new");
    f.run ("project.open", {{"path", folder}});
    CHECK (largestDifference (before, f.render (13, rate)) < 1.0e-4f);
}

TEST_CASE ("T-121 a clip that starts exactly between two samples plays its file without jumps", "[clip-join]")
{
    Fixture f;
    f.tempo (96); // beat 1 is sample 27562.5 at 44.1 kHz
    const auto source = noise (10, 5.0, 44100, 1);
    f.audioClip (1, 0, source, 44100);
    const auto rendered = f.render (9, 44100);
    // 24-bit file; the first sample after the clip start is number 27563 and plays the first one of the file
    float largest = 0.0f;
    for (int i = 27563; i < 27563 + source.getNumSamples() - 1; ++i)
        largest = juce::jmax (largest, std::abs (rendered.getSample (0, i) - source.getSample (0, i - 27563)));
    CHECK (largest < 1.0e-4f);
}

TEST_CASE ("T-121 AC2 joining clips of any sample rates leaves the render unchanged", "[clip-join]")
{
    // The clips begin off the audio block grid and, at 133 BPM, between two samples. The join renders at the highest
    // rate of the files.
    struct Rates
    {
        double first, second, render;
    };
    const auto rates = GENERATE (Rates{48000, 48000, 48000}, Rates{44100, 44100, 48000}, Rates{48000, 48000, 44100},
                                 Rates{44100, 48000, 48000}, Rates{44100, 44100, 96000}, Rates{96000, 96000, 44100},
                                 Rates{48000, 96000, 96000}, Rates{48000, 96000, 48000});
    const auto tempo = GENERATE (120.0, 133.0);
    CAPTURE (rates.first, rates.second, rates.render, tempo);
    Fixture f;
    f.tempo (tempo);
    const auto a = f.audioClip (1.3, 3, noise (1, 1.7, rates.first, 1), rates.first);
    f.run ("clip.setOffset", {{"clipId", a}, {"offset", 0.21}});
    const auto b = f.audioClip (6.17, 2, noise (2, 1.3, rates.second, 2), rates.second);
    f.run ("clip.setGain", {{"clipId", b}, {"gainDb", -4}});
    const auto before = f.render (10, rates.render);
    CHECK (before.getMagnitude (0, before.getNumSamples()) > 0.1f);
    f.join ({a, b});
    const auto after = f.render (10, rates.render);
    REQUIRE (after.getNumSamples() == before.getNumSamples());

    // Where a clip is cut off in the middle of its sound, the resampler looks two samples of the file across the cut:
    // before the join at the rest of the file, after it at silence. This happens only when the joined file is
    // resampled.
    const auto fileRate = juce::jmax (rates.first, rates.second);
    const auto margin = juce::exactlyEqual (fileRate, rates.render) ? 0.0 : 2.0 * rates.render / fileRate + 1.0;
    const auto isAtCut = [&] (int sample)
    {
        return margin > 0.0 &&
               std::ranges::any_of (std::array{1.3, 4.3, 6.17, 8.17}, [&] (double beat)
                                    { return std::abs (sample - beat * 60.0 / tempo * rates.render) <= margin; });
    };
    float largest = 0.0f;
    for (int ch = 0; ch < before.getNumChannels(); ++ch)
        for (int i = 0; i < before.getNumSamples(); ++i)
            if (!isAtCut (i))
                largest = std::max (largest, std::abs (before.getSample (ch, i) - after.getSample (ch, i)));
    CHECK (largest < 1.0e-4f);
}

TEST_CASE ("T-121 AC2 files of two sample rates, joined and rendered at the lower one, keep the sound", "[clip-join]")
{
    // The first file is resampled twice then, which only treble shows (docs/decisions/T-121.md).
    Fixture f;
    auto quiet = sine (440, 1.5, 44100), quiet2 = sine (300, 1.5, 48000);
    for (auto* buffer : {&quiet, &quiet2}) // no cuts
    {
        buffer->applyGainRamp (0, 9000, 0.0f, 1.0f);
        buffer->applyGainRamp (buffer->getNumSamples() - 9000, 9000, 1.0f, 0.0f);
    }
    const auto a = f.audioClip (1.3, 0, quiet, 44100);
    const auto b = f.audioClip (6.17, 0, quiet2, 48000);
    CHECK (f.changeByJoining ({a, b}, 10, 44100) < 1.0e-4f);
}

TEST_CASE ("T-121 AC2 parts of one recording become one clip of the same file again", "[clip-join]")
{
    Fixture f;
    f.tempo (133);
    const auto id = f.audioClip (1, 0, noise (5, 4.0, 48000, 2));
    f.run ("clip.setGain", {{"clipId", id}, {"gainDb", -3}});
    f.run ("clip.setFades", {{"clipId", id}, {"fadeIn", 0.5}, {"fadeOut", 0.75}});
    const auto original = f.clips (f.audioTrack).at (0);
    const auto second = idOf (f.run ("clip.split", {{"clipId", id}, {"beat", 3.3}}).at ("second"));
    const auto third = idOf (f.run ("clip.split", {{"clipId", second}, {"beat", 5.1}}).at ("second"));
    const auto files = f.storedFiles();
    const auto before = f.render (11);

    SECTION ("untouched: no new file, everything as before the splits")
    {
        auto joined = f.join ({id, second, third});
        CHECK (joined.at ("id") != original.at ("id"));
        joined["id"] = original.at ("id");
        CHECK (joined == original);
        CHECK (f.storedFiles() == files);
        CHECK (largestDifference (before, f.render (11)) < 1.0e-4f);
    }
    SECTION ("with another gain or a fade between them: rendered")
    {
        if (GENERATE (true, false))
            f.run ("clip.setGain", {{"clipId", second}, {"gainDb", -9}});
        else
            f.run ("clip.setFades", {{"clipId", second}, {"fadeIn", 0.1}});
        CHECK (f.changeByJoining ({id, second, third}, 11) < 1.0e-4f);
        CHECK (f.storedFiles() == files + 1);
    }
    SECTION ("a setting changed and changed back")
    {
        f.run ("clip.setGain", {{"clipId", second}, {"gainDb", -9}});
        f.run ("clip.setGain", {{"clipId", second}, {"gainDb", -3}});
        f.run ("clip.update", {{"clipId", third}, {"muted", true}});
        f.run ("clip.update", {{"clipId", third}, {"muted", false}});
        CHECK (f.changeByJoining ({id, second, third}, 11) < 1.0e-4f);
        CHECK (f.storedFiles() == files);
    }
    SECTION ("a property that only one part has, although its value is 0: rendered")
    {
        auto& edit = f.dispatcher.context().project()->edit();
        for (auto* const track : tracktion::getAudioTracks (edit))
            for (auto* const clip : track->getClips())
                if (clip->itemID.toString().toStdString() == second)
                    clip->state.setProperty ("vibeFutureSetting", 0, nullptr);
        CHECK (f.changeByJoining ({id, second, third}, 11) < 1.0e-4f);
        CHECK (f.storedFiles() == files + 1);
    }
    SECTION ("the parts of a looped clip")
    {
        f.run ("clip.delete", {{"clipId", second}});
        f.run ("clip.delete", {{"clipId", third}});
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopLength", 1.7}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 9}});
        const auto part = idOf (f.run ("clip.split", {{"clipId", id}, {"beat", 6.2}}).at ("second"));
        const auto joinedFiles = f.storedFiles();
        CHECK (f.changeByJoining ({part, id}, 11) < 1.0e-4f);
        CHECK (f.storedFiles() == joinedFiles);
        CHECK (f.clips (f.audioTrack).at (0).contains ("loop"));
    }
}

TEST_CASE ("T-121 AC2 warped and pitched clips are joined as they sound and follow the tempo", "[clip-join]")
{
    Fixture f;
    const auto warped = f.audioClip (0, 0, noise (6, 2.0, 48000, 2));
    f.run ("clip.setWarp", {{"clipId", warped}, {"enabled", true}, {"sourceBpm", 100}});
    const auto pitched = f.audioClip (5, 2, noise (7, 2.0, 48000, 1));
    f.run ("clip.setPitch", {{"clipId", pitched}, {"semitones", 3}});
    CHECK (f.changeByJoining ({warped, pitched}, 9) < 1.0e-4f);

    const auto joined = f.clips (f.audioTrack).at (0);
    CHECK (joined.at ("warp").at ("sourceBpm") == 120);
    CHECK (joined.at ("warp").at ("state") == "ready");
    CHECK_FALSE (joined.contains ("pitch"));
    f.tempo (90);
    CHECK (f.clips (f.audioTrack).at (0).at ("length") == joined.at ("length"));
}

TEST_CASE ("T-121 AC2 clips that a faster tempo made overlap are joined as they sound together", "[clip-join]")
{
    Fixture f;
    const auto a = f.audioClip (0, 4, noise (8, 2.0, 48000, 1));
    const auto b = f.audioClip (4, 4, noise (9, 2.0, 48000, 1));
    f.tempo (150);
    CHECK (f.changeByJoining ({a, b}, 12) < 1.0e-4f);
}

TEST_CASE ("T-121 AC3 one undo restores the original clips with their ids", "[clip-join]")
{
    Fixture f;
    const auto check = [&] (const std::string& track, const std::vector<std::string>& ids)
    {
        const auto before = f.clips (track);
        const auto steps = f.undoSteps();
        const auto joined = f.run ("clip.join", {{"clipIds", ids}}).at ("clip");
        CHECK (std::find (ids.begin(), ids.end(), idOf (joined)) == ids.end());
        CHECK (f.undoSteps() == steps + 1);
        CHECK (f.clips (track) == json::array ({joined}));
        f.run ("edit.undo");
        CHECK (f.clips (track) == before);
        CHECK (f.undoSteps() == steps);
        f.run ("edit.redo");
        CHECK (f.clips (track) == json::array ({joined}));
    };
    check (f.midiTrack,
           {f.midiClip (0, 2, json::array ({note (60, 0, 1)})), f.midiClip (3, 2, json::array ({note (64, 0, 1)}))});
    check (f.audioTrack, {f.audioClip (0, 1, noise (1, 1.0, 48000, 1)), f.audioClip (2, 1, noise (2, 1.0, 48000, 1))});
}

TEST_CASE ("T-121 AC3 clips that cannot be joined fail and change nothing", "[clip-join]")
{
    Fixture f;
    const auto a = f.midiClip (0, 2, json::array ({note (60, 0, 1)}));
    const auto b = f.midiClip (2, 2, json::array ({note (62, 0, 1)}));
    const auto c = f.midiClip (4, 2, json::array ({note (64, 0, 1)}));
    const auto elsewhere = f.midiClip (6, 2, json::array ({note (64, 0, 1)}), f.createTrack ("midi"));
    const auto audio = f.audioClip (0, 1, noise (1, 1.0, 48000, 1));
    const auto audio2 = f.audioClip (2, 1, noise (2, 1.0, 48000, 1));

    const auto path = [&] (const json& ids, ErrorCode code = ErrorCode::invalidParams)
    { return f.fails ("clip.join", {{"clipIds", ids}}, code).value ("path", ""); };
    CHECK (path (json::array()) == "params.clipIds");
    CHECK (path ({a}) == "params.clipIds");
    CHECK (path (json::array ({a, a})) == "params.clipIds");
    CHECK (path (json::array ({a, b, elsewhere})) == "params.clipIds[2]");
    CHECK (path (json::array ({a, audio})) == "params.clipIds[1]");
    path (json::array ({a, "999999"}), ErrorCode::clipNotFound);

    const auto between = f.fails ("clip.join", {{"clipIds", {a, c}}}, ErrorCode::clipOverlap);
    CHECK (between.at ("clipId") == b);

    // A clip whose file is missing would be silent for good.
    const auto files = f.storedFiles();
    for (const auto& file : f.dispatcher.context().project()->audioRoot().getChildFile ("audio").findChildFiles (
             juce::File::findFiles, false))
        if (f.clips (f.audioTrack)
                .at (1)
                .at ("audioFile")
                .get<std::string>()
                .ends_with (file.getFileName().toStdString()))
            REQUIRE (file.deleteFile());
    f.fails ("clip.join", {{"clipIds", {audio, audio2}}}, ErrorCode::ioError);
    CHECK (f.storedFiles() == files - 1);
}

TEST_CASE ("T-121 the clean-up of abandoned joins deletes only files with a name that a join makes", "[clip-join]")
{
    const vibe::test::TempDir temp;
    const juce::String uuid = juce::Uuid().toString();
    // An abandoned lock for every name, as Windows gives for any name: only the name can protect these files.
    const auto makeAbandoned = [&temp] (const juce::String& name)
    {
        const auto file = temp.file (name);
        REQUIRE (file.replaceWithText ("audio"));
        juce::InterProcessLock lock (name);
        REQUIRE (lock.enter (1000)); // another test run may use the same name
        lock.exit();
        return file;
    };
    // No process has this number on any platform.
    const auto abandoned = makeAbandoned ("join-99999999999-" + uuid + ".wav");
    std::vector<juce::File> kept;
    for (const auto& name :
         {juce::String ("join-verse.wav"), juce::String ("join-.wav"), juce::String ("join-1.wav"),
          juce::String ("join-12-verse.wav"), "join-" + uuid + ".wav", "join--" + uuid + ".wav",
          "join-verse-" + uuid + ".wav", "join-12-" + uuid.dropLastCharacters (1) + ".wav", "join-12-" + uuid + "0.wav",
          "join-12-" + uuid.dropLastCharacters (1) + "g.wav", "join-12-" + uuid + "-verse.wav",
          "join-12-3-" + uuid + ".wav", "my join-12-" + uuid + ".wav", "join-12-" + uuid + ".flac"})
        kept.push_back (makeAbandoned (name));
    // The name that a join really uses has the form, and a file of this process stays.
    const vibe::model::JoinRenderFile inUse (abandoned.getParentDirectory());
    REQUIRE (inUse.file.replaceWithText ("audio"));
    CHECK (vibe::model::isJoinRenderFile (inUse.file));

    vibe::model::deleteAbandonedJoinFiles (abandoned.getParentDirectory());

    CHECK_FALSE (abandoned.exists());
    CHECK (inUse.file.existsAsFile());
    for (const auto& file : kept)
    {
        INFO (file.getFileName());
        CHECK (file.existsAsFile());
        CHECK_FALSE (vibe::model::isJoinRenderFile (file));
        vibe::deleteLockFile (file.getFileName());
    }
}

TEST_CASE ("T-121 a join that needs too long a file fails with limit_exceeded", "[clip-join]")
{
    Fixture f;
    const auto a = f.audioClip (0, 1, noise (1, 1.0, 48000, 1));
    const auto b = f.audioClip (4000, 1, noise (2, 1.0, 48000, 1)); // 33 minutes
    const auto data = f.fails ("clip.join", {{"clipIds", {a, b}}}, ErrorCode::limitExceeded);
    CHECK (data == json{{"what", "minutes"}, {"limit", 30}});
}

TEST_CASE ("T-121 clip.join works in edit.batch, also with references", "[clip-join]")
{
    Fixture f;
    const auto a = f.audioClip (0, 1, noise (1, 1.0, 48000, 1));
    const auto b = f.audioClip (2, 1, noise (2, 1.0, 48000, 1));
    const auto entry = [] (const char* method, const json& params)
    { return json{{"method", method}, {"params", params}}; };
    const auto reference = [] (int index, const char* path) { return json{{"$result", index}, {"path", path}}; };
    const auto commands = json::array (
        {entry ("clip.setPitch", {{"clipId", a}, {"semitones", 2}}), entry ("clip.join", {{"clipIds", {a, b}}}),
         entry ("clip.setGain", {{"clipId", reference (1, "clip.id")}, {"gainDb", -6}}),
         entry ("clip.duplicate", {{"clipId", reference (1, "clip.id")}}),
         entry ("clip.join", {{"clipIds", {reference (1, "clip.id"), reference (3, "clip.id")}}})});
    f.undoable ("edit.batch", {{"commands", commands}});
    const auto clips = f.clips (f.audioTrack);
    REQUIRE (clips.size() == 1);
    CHECK (clips.at (0).at ("length") == 6);

    // A later command that fails takes the join back.
    f.run ("edit.undo");
    auto failing = commands;
    failing.push_back (entry ("clip.delete", {{"clipId", "999999"}}));
    f.fails ("edit.batch", {{"commands", failing}}, ErrorCode::clipNotFound);
}

TEST_CASE ("T-121 stop, reads and playback go on while a long join renders, alone and in a batch", "[clip-join]")
{
    using vibe::test::Clock;
    using vibe::test::entry;
    vibe::test::Rig rig;
    rig.addSine();
    const auto track = rig.track ("audio");
    rig.run ("mixer.setVolume", {{"trackId", track}, {"volumeDb", -60}});
    const auto file = rig.files.file ("short.wav");
    REQUIRE (vibe::test::writeSineWav (file, 1.0, 300.0));
    auto ids = json::array();
    for (const double start : {0.0, 1200.0}) // 10 minutes
        ids.push_back (
            rig.run ("clip.importAudio",
                     {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
                .at ("clip")
                .at ("id"));
    rig.play();

    const bool inBatch = GENERATE (false, true);
    CAPTURE (inBatch);
    const auto historyBefore = rig.undoSteps();
    rig.listener.kept = 0;
    rig.listener.keeping = true;
    const json params{{"clipIds", ids}};
    if (inBatch)
        rig.sendBatch (json::array ({entry ("clip.join", params)}));
    else
        rig.agent->send (1, "clip.join", params);

    // On a thread of its own: this one runs the server, so it is inside the join.
    struct
    {
        int reads = 0, clipsSeen = 0;
        double longest = 0.0;
        bool stoppedDuringJoin = false;
    } seen;
    const auto done = [&rig] { return rig.agent->response (1).has_value(); };
    auto user = std::async (
        std::launch::async,
        [&]
        {
            const auto ask = [&] (int id, const char* method)
            {
                const auto sent = Clock::now();
                rig.user->send (id, method);
                while (!rig.user->response (id) && Clock::now() - sent < std::chrono::seconds (60))
                    juce::Thread::sleep (1);
                return *rig.user->response (id);
            };
            juce::Thread::sleep (300);
            for (int id = 100; id < 110 && !done(); ++id)
            {
                const auto sent = Clock::now();
                const auto answer = ask (id, "project.get");
                if (done())
                    break;
                ++seen.reads;
                seen.longest =
                    juce::jmax (seen.longest, std::chrono::duration<double, std::milli> (answer.time - sent).count());
                seen.clipsSeen =
                    static_cast<int> (answer.content.at ("result").at ("tracks").at (1).at ("clips").size());
                juce::Thread::sleep (30);
            }
            rig.listener.keeping = false;
            ask (200, "transport.stop");
            for (int i = 0; i < 100 && rig.listener.audible.load(); ++i)
                juce::Thread::sleep (5);
            seen.stoppedDuringJoin = !rig.listener.audible.load() && !done();
        });
    REQUIRE (rig.pumpUntil (
        [&] { return done() && user.wait_for (std::chrono::seconds (0)) == std::future_status::ready; }));
    user.get();

    CHECK (seen.reads >= 3);
    CHECK (seen.clipsSeen == 2);  // the project as it was
    CHECK (seen.longest < 500.0); // the whole join takes seconds
    CHECK (seen.stoppedDuringJoin);
    CHECK (worstBreak (rig.listener) < 0.01);

    const auto response = rig.batchResponse();
    INFO (response.dump());
    CHECK (response.contains ("result"));
    CHECK (rig.undoSteps() == historyBefore + 1);
    CHECK (rig.run ("project.get").at ("tracks").at (1).at ("clips").size() == 1);
}

TEST_CASE ("T-121 a join waits for audio that is still being stretched without holding others up", "[clip-join]")
{
    using vibe::test::entry;
    vibe::test::Rig rig;
    const auto track = rig.track ("audio");
    const auto file = rig.files.file ("source.wav");
    REQUIRE (vibe::test::writeSineWav (file, 1.0, 300.0));
    auto ids = json::array();
    for (const double start : {0.0, 4.0})
        ids.push_back (
            rig.run ("clip.importAudio",
                     {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
                .at ("clip")
                .at ("id"));

    std::atomic<bool> release{false};
    vibe::model::StretchedAudioCache::TestHooks hooks;
    hooks.stretch = [&release] (const juce::File& source, const juce::File& destination,
                                const vibe::audio::StretchSettings& settings, const std::atomic<bool>& cancel,
                                std::atomic<std::int64_t>& samplesDone)
    {
        while (!release && !cancel)
            juce::Thread::sleep (2);
        return vibe::audio::stretchAudioFile (source, destination, settings, cancel, samplesDone);
    };
    auto* const cache = vibe::stretchedAudioCache (rig.host.engine());
    REQUIRE (cache != nullptr);
    cache->setHooksForTests (hooks);
    const json pitch{{"clipId", ids.at (0)}, {"semitones", 5}};
    const json join{{"clipIds", ids}};

    // On a thread of its own: this one runs the server, so it can be inside the join.
    const auto askDuringJoin = [&] (const char* method, const json& params)
    {
        auto user = std::async (std::launch::async,
                                [&, params]
                                {
                                    juce::Thread::sleep (200);
                                    rig.user->send (2, method, params);
                                    for (int i = 0; i < 2000 && !rig.user->response (2); ++i)
                                        juce::Thread::sleep (5);
                                    const bool waiting = !rig.agent->response (1);
                                    release = true;
                                    return waiting;
                                });
        REQUIRE (rig.pumpUntil ([&] { return rig.agent->response (1).has_value(); }));
        CHECK (user.get()); // answered before the join
        REQUIRE (rig.user->response (2).has_value());
        CHECK (rig.user->response (2)->content.contains ("result"));
    };
    SECTION ("known before: in the queue, so that others can also edit")
    {
        rig.run ("clip.setPitch", pitch);
        rig.agent->send (1, "clip.join", join);
        askDuringJoin ("mixer.setVolume", {{"trackId", track}, {"volumeDb", -3}});
    }
    SECTION ("made by the same batch: in the command, so others read")
    {
        rig.sendBatch (json::array ({entry ("clip.setPitch", pitch), entry ("clip.join", join)}));
        askDuringJoin ("project.get", json::object());
        CHECK (rig.user->response (2)->content.at ("result").at ("tracks").at (0).at ("clips").size() == 2);
    }
    const auto response = rig.batchResponse();
    INFO (response.dump());
    CHECK (response.contains ("result"));
    CHECK (rig.run ("project.get").at ("tracks").at (0).at ("clips").size() == 1);
}

TEST_CASE ("T-121 a join during a recording, or right after it was requested, leaves the take alone",
           "[clip-join][recording][testdevices]")
{
    vibe::test::Rig rig;
    const auto track = rig.track ("audio");
    const auto file = rig.files.file ("short.wav");
    REQUIRE (vibe::test::writeSineWav (file, 1.0, 300.0));
    auto ids = json::array();
    for (const double start : {0.0, 240.0}) // 2 minutes
        ids.push_back (
            rig.run ("clip.importAudio",
                     {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
                .at ("clip")
                .at ("id"));
    const auto recorded = rig.track ("audio");
    rig.run ("track.setInput", {{"trackId", recorded}, {"audioChannels", json::array ({"Test In 1"})}});
    rig.run ("track.setArmed", {{"trackId", recorded}, {"armed", true}});
    const auto steps = rig.undoSteps();

    const bool atOnce = GENERATE (false, true);
    CAPTURE (atOnce);
    if (atOnce)
    {
        // The take starts from a later message, usually after the join has begun; the order is not guaranteed.
        rig.agent->send (1, "transport.record");
        rig.agent->send (2, "clip.join", {{"clipIds", ids}});
    }
    else
    {
        rig.run ("transport.record");
        REQUIRE (rig.pumpUntil ([&] { return rig.position() > 0.5; }));
        rig.agent->send (2, "clip.join", {{"clipIds", ids}});
    }
    const auto response = rig.batchResponse (2);
    INFO (response.dump());
    REQUIRE (response.contains ("result"));
    CHECK (rig.run ("transport.get").at ("recording").at ("active").get<bool>());
    const auto position = rig.position();
    REQUIRE (rig.pumpUntil ([&] { return rig.position() > position + 1.0; })); // it goes on
    const auto end = rig.position();
    rig.run ("transport.stop");

    const auto project = rig.run ("project.get");
    CHECK (project.at ("tracks").at (0).at ("clips") == json::array ({response.at ("result").at ("clip")}));
    const auto takes = project.at ("tracks").at (1).at ("clips");
    REQUIRE (takes.size() == 1);
    CHECK (takes.at (0).at ("length").get<double>() > end - 0.2);
    CHECK (rig.undoSteps() == steps + 2); // the join and the take
    rig.run ("edit.undo");
    CHECK (rig.run ("project.get").at ("tracks").at (1).at ("clips").empty());
    rig.run ("edit.undo");
    CHECK (rig.run ("project.get").at ("tracks").at (0).at ("clips").size() == 2);
}
