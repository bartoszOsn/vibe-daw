// T-147: commands for single sampler sounds (sampler.addSound, addKit, updateSound, removeSound, getPeaks), choke
// groups, sound ids, and playing notes that go on while other sounds change. The sampler itself: SamplerTests.cpp.

#include "support/AllocationCounter.h"
#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Sampler.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double rate = 48000.0;
constexpr int blockSize = 480; // 10 ms

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** A constant value: what a voice plays is then its gain. */
juce::AudioBuffer<float> constant (float value, double seconds)
{
    juce::AudioBuffer<float> buffer (1, static_cast<int> (seconds * rate));
    juce::FloatVectorOperations::fill (buffer.getWritePointer (0), value, buffer.getNumSamples());
    return buffer;
}

/** A project with one sampler, played block by block without a transport, as the audio thread would. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir files;
    std::string sampler;

    Fixture()
    {
        call ("project.new");
        const auto track = call ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
        sampler = call ("device.addInstrument", {{"trackId", track}, {"pluginId", "sampler"}})
                      .at ("device")
                      .at ("id")
                      .get<std::string>();
        pumpMessageLoop();
    }

    json call (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    /** A sampler command with the sampler's id added to `params`. */
    json run (std::string_view method, json params = json::object())
    {
        params["deviceId"] = sampler;
        return call (method, params);
    }

    /** Runs a sampler command that must fail and change nothing; returns the error. */
    vibe::commands::CommandError refused (std::string_view method, json params, ErrorCode code)
    {
        const auto before = sounds();
        const auto history = call ("edit.getHistory");
        params["deviceId"] = sampler;
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        CHECK (sounds() == before);
        CHECK (call ("edit.getHistory") == history);
        return result.error();
    }

    json sounds() { return run ("sampler.getSounds").at ("sounds"); }

    std::string undoDescription() { return call ("edit.getHistory").value ("undoDescription", std::string()); }
    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    std::string write (const juce::String& name, const juce::AudioBuffer<float>& audio, int bits = 32)
    {
        const auto file = files.file (name);
        REQUIRE (vibe::test::writeWav (file, audio, rate, bits));
        return pathOf (file);
    }

    /** Adds a sound on one key and returns its id. */
    std::string add (const std::string& path, int key, json extra = json::object())
    {
        extra["filePath"] = path;
        for (const auto* field : {"rootNote", "lowNote", "highNote"})
            extra[field] = key;
        return run ("sampler.addSound", {{"sound", extra}}).at ("sound").at ("id").get<std::string>();
    }

    vibe::audio::BuiltinSamplerPlugin& plugin()
    {
        const auto location = vibe::model::findDevice (dispatcher.context().project()->edit(), sampler);
        REQUIRE (location);
        auto* found = vibe::model::asSampler (*location->plugin);
        REQUIRE (found != nullptr);
        return *found;
    }

    void startPlaying() { plugin().initialise ({tracktion::TimePosition(), rate, blockSize}); }

    /** The next blocks of stereo output; the notes are switched on (velocity 127) at sample `onAt` of the first block,
       or off at its start. */
    juce::AudioBuffer<float> play (int blocks, const std::vector<int>& on = {}, const std::vector<int>& off = {},
                                   int onAt = 0)
    {
        juce::AudioBuffer<float> all (2, blocks * blockSize);
        juce::AudioBuffer<float> buffer (2, blockSize);
        tracktion::MidiMessageArray midi;
        for (const auto note : on)
            midi.addMidiMessage (juce::MidiMessage::noteOn (1, note, static_cast<juce::uint8> (127)), onAt / rate, {});
        for (const auto note : off)
            midi.addMidiMessage (juce::MidiMessage::noteOff (1, note), 0.0, {});
        auto& sampled = plugin();
        for (int block = 0; block < blocks; ++block)
        {
            const tracktion::PluginRenderContext context (&buffer, juce::AudioChannelSet::stereo(), 0, blockSize, &midi,
                                                          0.0, {}, true, false, false, false);
            const vibe::test::ScopedAllocationCount allocations;
            sampled.applyToBuffer (context);
            CHECK (allocations.count() == 0);
            midi.clear();
            for (int channel = 0; channel < 2; ++channel)
                all.copyFrom (channel, block * blockSize, buffer, channel, 0, blockSize);
        }
        return all;
    }
};

bool identical (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    if (a.getNumSamples() != b.getNumSamples())
        return false;
    for (int channel = 0; channel < 2; ++channel)
        if (!std::equal (a.getReadPointer (channel), a.getReadPointer (channel) + a.getNumSamples(),
                         b.getReadPointer (channel)))
            return false;
    return true;
}

float lastSample (const juce::AudioBuffer<float>& audio, int channel = 0)
{
    return audio.getSample (channel, audio.getNumSamples() - 1);
}

bool isNear (double a, double b, double tolerance = 1.0e-4)
{
    return std::abs (a - b) <= tolerance;
}
} // namespace

TEST_CASE ("T-147 AC1 each command changes only its sound, is one undo step and does not cut notes of other sounds",
           "[commands][undo][sampler]")
{
    Fixture f;
    const auto sine = f.write ("sine.wav", vibe::test::sineBuffer (2.0, 331.0, rate, 1));
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto other = f.write ("other.wav", constant (0.125f, 0.5));

    const auto held = f.add (sine, 60);
    const auto edited = f.add (hit, 40);
    const auto before = f.sounds();
    REQUIRE (before.size() == 2);

    struct Case
    {
        const char* command;
        json params;
        std::size_t soundsAfter;
    };
    const std::vector<Case> cases{
        {"sampler.addSound", {{"sound", {{"filePath", other}, {"lowNote", 41}, {"highNote", 42}}}}, 3},
        {"sampler.addKit", {{"filePaths", {other, hit}}, {"firstNote", 70}}, 4},
        {"sampler.updateSound",
         {{"soundId", edited},
          {"name", "Clap"},
          {"rootNote", 45},
          {"lowNote", 44},
          {"highNote", 46},
          {"gainDb", -6},
          {"pan", 0.5},
          {"startSeconds", 0.1},
          {"endSeconds", 0.2},
          {"chokeGroup", 3}},
         2},
        {"sampler.updateSound", {{"soundId", edited}, {"filePath", other}}, 2},
        {"sampler.removeSound", {{"soundId", edited}}, 1},
    };

    // What the held note sounds like if nothing changes.
    f.startPlaying();
    const auto reference = f.play (60, {60});

    for (const auto& test : cases)
    {
        DYNAMIC_SECTION (test.command << " " << test.params.dump())
        {
            f.startPlaying();
            auto played = f.play (60, {60});
            CHECK (identical (played, reference));

            f.startPlaying();
            const auto append = [] (juce::AudioBuffer<float>& all, const juce::AudioBuffer<float>& more)
            {
                const auto length = all.getNumSamples();
                all.setSize (2, length + more.getNumSamples(), true);
                for (int channel = 0; channel < 2; ++channel)
                    all.copyFrom (channel, length, more, channel, 0, more.getNumSamples());
            };
            played = f.play (15, {60});
            const auto steps = f.undoSteps();
            f.run (test.command, test.params);
            CHECK (f.undoSteps() == steps + 1);
            CHECK (f.undoDescription() == test.command);
            append (played, f.play (15));

            const auto after = f.sounds();
            REQUIRE (after.size() == test.soundsAfter);
            CHECK (after[0] == before[0]);
            CHECK (after != before);

            f.call ("edit.undo");
            CHECK (f.undoSteps() == steps);
            CHECK (f.sounds() == before);
            pumpMessageLoop();
            append (played, f.play (15));

            f.call ("edit.redo");
            CHECK (f.sounds() == after);
            pumpMessageLoop();
            append (played, f.play (15));
            CHECK (identical (played, reference));
        }
    }
    CHECK (held == "s1");
}

TEST_CASE ("T-147 AC1 updating sets only the given values; replacing the file keeps the keys and settings",
           "[commands][sampler]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto other = f.write ("other.wav", constant (0.125f, 1.0));
    const auto id = f.add (hit, 40, {{"gainDb", -3}, {"pan", -1}, {"startSeconds", 0.1}, {"endSeconds", 0.3}});
    auto expected = f.sounds()[0];
    CHECK (expected.at ("name") == "hit");
    CHECK (expected.at ("startSeconds") == 0.1);
    CHECK (expected.at ("endSeconds") == 0.3);
    CHECK (expected.at ("chokeGroup") == 0);

    expected["name"] = "Kick";
    CHECK (f.run ("sampler.updateSound", {{"soundId", id}, {"name", " Kick "}}).at ("sound") == expected);
    expected["highNote"] = 50;
    CHECK (f.run ("sampler.updateSound", {{"soundId", id}, {"highNote", 50}}).at ("sound") == expected);

    // Nothing new: no undo step.
    const auto steps = f.undoSteps();
    f.run ("sampler.updateSound", {{"soundId", id}, {"highNote", 50}, {"pan", -1}});
    f.run ("sampler.updateSound", {{"soundId", id}});
    CHECK (f.undoSteps() == steps);

    // An end at or behind the end of the file is "the end of the file".
    expected.erase ("endSeconds");
    CHECK (f.run ("sampler.updateSound", {{"soundId", id}, {"endSeconds", 0.5}}).at ("sound") == expected);

    // Another file: name, start and end are those of the new one, the rest stays.
    auto replaced = f.run ("sampler.updateSound", {{"soundId", id}, {"filePath", other}}).at ("sound");
    CHECK (replaced.at ("audioFile") != expected.at ("audioFile"));
    expected["audioFile"] = replaced.at ("audioFile");
    expected["name"] = "other";
    expected["startSeconds"] = 0.0;
    CHECK (replaced == expected);
    replaced = f.run ("sampler.updateSound", {{"soundId", id}, {"filePath", hit}, {"name", "A"}, {"startSeconds", 0.2}})
                   .at ("sound");
    CHECK (replaced.at ("name") == "A");
    CHECK (replaced.at ("startSeconds") == 0.2);
}

TEST_CASE ("T-147 AC1 sounds that share one file keep their own names", "[commands][sampler]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto a = f.add (hit, 40, {{"name", "A"}});
    const auto b = f.add (hit, 41, {{"name", "B"}});
    f.add (hit, 42, {{"name", "C"}});
    const auto before = f.sounds();
    const auto file = before[0].at ("audioFile");

    // Its own file again: nothing changes, also for the sounds before the last.
    const auto steps = f.undoSteps();
    f.run ("sampler.updateSound", {{"soundId", a}, {"filePath", file}});
    f.run ("sampler.updateSound", {{"soundId", b}, {"filePath", file}});
    CHECK (f.sounds() == before);
    CHECK (f.undoSteps() == steps);

    const auto onKey = [&] (int key)
    { return json{{"filePath", file}, {"rootNote", key}, {"lowNote", key}, {"highNote", key}}; };
    const auto set = [&] (const json& sounds)
    { return f.run ("sampler.setSounds", {{"sounds", sounds}}).at ("sounds"); };
    CHECK (set ({onKey (40), onKey (41), onKey (42)}) == before);
    CHECK (f.undoSteps() == steps);

    // Another order, and one less: every sound still has its own name and id.
    CHECK (set ({onKey (42), onKey (40), onKey (41)}) == json::array ({before[2], before[0], before[1]}));
    f.call ("edit.undo");
    CHECK (set (json::array ({onKey (41), onKey (42)})) == json::array ({before[1], before[2]}));
    f.call ("edit.undo");

    // With other settings they are matched in order; a given name wins.
    auto named = onKey (51);
    named["name"] = "Mine";
    const auto moved = set ({onKey (50), named, onKey (52)});
    CHECK (moved[0].at ("name") == "A");
    CHECK (moved[1].at ("name") == "Mine");
    CHECK (moved[2].at ("name") == "C");
    for (std::size_t i = 0; i < 3; ++i)
        CHECK (moved[i].at ("id") == before[i].at ("id"));
}

TEST_CASE ("T-147 AC1 a gesture on a sound is heard at once, without cutting any note, and is one undo step",
           "[commands][undo][gesture][sampler]")
{
    Fixture f;
    const auto id = f.add (f.write ("a.wav", constant (0.5f, 4.0)), 60);
    const auto before = f.sounds();
    f.startPlaying();
    CHECK (juce::exactlyEqual (lastSample (f.play (2, {60})), 0.5f));

    const auto steps = f.undoSteps();
    const auto drag = [&] (const char* phase, double gainDb, double pan)
    {
        f.run ("sampler.updateSound",
               {{"soundId", id}, {"gainDb", gainDb}, {"pan", pan}, {"gesture", {{"id", "drag"}, {"phase", phase}}}});
    };
    // A change in every block, also while the last one is still ramping: always continuous, never silent.
    auto previous = 0.5f;
    float largestStep = 0.0f;
    float quietest = 1.0f;
    for (int i = 0; i <= 12; ++i)
    {
        drag (i == 0 ? "begin" : "update", -0.5 * i, 0.0);
        const auto audio = f.play (1);
        for (int sample = 0; sample < audio.getNumSamples(); ++sample)
        {
            const auto value = audio.getSample (0, sample);
            largestStep = std::max (largestStep, std::abs (value - previous));
            quietest = std::min (quietest, value);
            previous = value;
        }
    }
    CHECK (largestStep < 0.001f);
    CHECK (quietest > 0.24f);
    CHECK (f.undoSteps() == steps);
    drag ("end", -6.0, 1.0);
    CHECK (f.undoSteps() == steps + 1);

    const auto audio = f.play (4);
    CHECK (juce::exactlyEqual (lastSample (audio, 0), 0.0f)); // hard right, +3 dB there (the law of the track pan)
    CHECK (isNear (lastSample (audio, 1), 0.5 * std::pow (10.0, -6.0 / 20.0) * std::sqrt (2.0)));
    CHECK (f.sounds()[0].at ("gainDb") == -6.0);

    f.call ("edit.undo");
    CHECK (f.sounds() == before);
    pumpMessageLoop();
    CHECK (juce::exactlyEqual (lastSample (f.play (4)), 0.5f));

    // Start and end can be dragged too; the file cannot.
    f.run ("sampler.updateSound",
           {{"soundId", id}, {"endSeconds", 1.0}, {"gesture", {{"id", "end"}, {"phase", "begin"}}}});
    f.run ("sampler.updateSound",
           {{"soundId", id}, {"endSeconds", 2.0}, {"gesture", {{"id", "end"}, {"phase", "end"}}}});
    CHECK (f.sounds()[0].at ("endSeconds") == 2.0);
    f.call ("edit.undo");
    CHECK (f.sounds() == before);
    const auto error = f.refused (
        "sampler.updateSound",
        {{"soundId", id}, {"filePath", before[0].at ("audioFile")}, {"gesture", {{"id", "file"}, {"phase", "begin"}}}},
        ErrorCode::invalidParams);
    CHECK (error.data.at ("path") == "params.filePath");
}

TEST_CASE ("T-147 AC1 notes of a removed or replaced sound fade out; key changes never leave a note hanging",
           "[sampler]")
{
    Fixture f;
    const auto id = f.add (f.write ("a.wav", constant (0.5f, 4.0)), 60);
    const auto other = f.write ("b.wav", constant (0.25f, 4.0));
    f.startPlaying();
    f.play (2, {60});

    SECTION ("removed")
    {
        f.run ("sampler.removeSound", {{"soundId", id}});
        const auto fade = f.play (1);
        CHECK (fade.getSample (0, 0) > 0.45f); // no click
        CHECK (fade.getSample (0, blockSize / 2) > 0.2f);
        CHECK (juce::exactlyEqual (f.play (2).getMagnitude (0, 2 * blockSize), 0.0f));
    }
    SECTION ("replaced")
    {
        f.run ("sampler.updateSound", {{"soundId", id}, {"filePath", other}});
        CHECK (f.play (1).getSample (0, 0) > 0.45f);
        CHECK (juce::exactlyEqual (f.play (2).getMagnitude (0, 2 * blockSize), 0.0f));
        CHECK (juce::exactlyEqual (lastSample (f.play (1, {60})), 0.25f));
    }
    SECTION ("other keys")
    {
        f.run ("sampler.updateSound", {{"soundId", id}, {"lowNote", 70}, {"highNote", 80}});
        CHECK (juce::exactlyEqual (lastSample (f.play (2)), 0.5f)); // the held note goes on
        f.play (2, {}, {60});
        CHECK (juce::exactlyEqual (f.play (1).getMagnitude (0, blockSize), 0.0f));
        CHECK (juce::exactlyEqual (f.play (1, {60}).getMagnitude (0, blockSize), 0.0f));
        CHECK (f.play (1, {72}).getMagnitude (0, blockSize) > 0.4f);
    }
}

TEST_CASE ("T-147 a sound plays from its start to its end, without a click at the end", "[sampler]")
{
    Fixture f;
    // A ramp: the value tells the position in the file (1 per second / 4).
    juce::AudioBuffer<float> ramp (1, static_cast<int> (2.0 * rate));
    for (int i = 0; i < ramp.getNumSamples(); ++i)
        ramp.setSample (0, i, static_cast<float> (i / rate / 4.0));
    const auto id = f.add (f.write ("ramp.wav", ramp), 60, {{"startSeconds", 1.0}, {"endSeconds", 1.1}});
    f.startPlaying();
    const auto audio = f.play (12, {60}); // 120 ms; the sound is 100 ms long
    CHECK (juce::exactlyEqual (audio.getSample (0, 0), 0.25f));
    CHECK (isNear (audio.getSample (0, 4000), 0.25 + 4000 / rate / 4.0));
    CHECK (isNear (audio.getSample (0, 4560), (0.25 + 4560 / rate / 4.0) / 2.0, 1.0e-3)); // half-way through the fade
    CHECK (std::abs (audio.getSample (0, 4799)) < 0.001f);
    CHECK (juce::exactlyEqual (audio.getMagnitude (0, 4801, audio.getNumSamples() - 4801), 0.0f));

    // An end that is moved before the playing position ends the note at once, softly.
    f.run ("sampler.updateSound", {{"soundId", id}, {"endSeconds", 2.0}});
    f.play (20, {60});
    f.run ("sampler.updateSound", {{"soundId", id}, {"endSeconds", 1.05}});
    const auto end = f.play (2);
    CHECK (end.getSample (0, 0) > 0.29f);
    CHECK (juce::exactlyEqual (end.getMagnitude (0, blockSize + 1, blockSize - 1), 0.0f));
}

TEST_CASE ("T-147 a playing note does not jump when the end moves before its position", "[sampler]")
{
    Fixture f;
    const auto id = f.add (f.write ("a.wav", constant (0.5f, 4.0)), 60);
    f.startPlaying();
    CHECK (juce::exactlyEqual (lastSample (f.play (5, {60})), 0.5f));

    // From one sample, over less than the fade, to a range longer than two fades.
    const auto end = GENERATE (0.00001, 0.001, 0.01, 0.03);
    CAPTURE (end);
    f.run ("sampler.updateSound", {{"soundId", id}, {"endSeconds", end}});
    const auto audio = f.play (3);
    auto previous = 0.5f;
    auto largestStep = 0.0f;
    for (int i = 0; i < audio.getNumSamples(); ++i)
    {
        largestStep = std::max (largestStep, std::abs (audio.getSample (0, i) - previous));
        previous = audio.getSample (0, i);
    }
    CHECK (largestStep < 0.0011f); // 0.5 over 10 ms is 0.00104 per sample
    CHECK (juce::exactlyEqual (audio.getMagnitude (0, blockSize + 1, 2 * blockSize - 1), 0.0f));

    // A new note ends where the sound ends now.
    const auto next = f.play (5, {60});
    const auto length = std::max (1, static_cast<int> (std::lround (end * rate)));
    CHECK (juce::exactlyEqual (next.getMagnitude (0, length + 1, next.getNumSamples() - length - 1), 0.0f));
}

TEST_CASE ("T-147 a choke in the middle of a block starts at the note", "[sampler]")
{
    Fixture f;
    f.add (f.write ("open.wav", constant (0.5f, 4.0)), 46, {{"chokeGroup", 1}});
    f.add (f.write ("closed.wav", constant (0.25f, 4.0)), 42, {{"chokeGroup", 1}});
    f.startPlaying();
    f.play (1, {46});

    constexpr int at = 150;
    const auto audio = f.play (1, {42}, {}, at);
    int wrongBefore = 0;
    for (int i = 0; i < at; ++i)
        wrongBefore += juce::exactlyEqual (audio.getSample (0, i), 0.5f) ? 0 : 1;
    CHECK (wrongBefore == 0);
    CHECK (isNear (audio.getSample (0, at), 0.25 + 0.5, 0.0025));        // softly
    CHECK (isNear (audio.getSample (0, at + 119), 0.25 + 0.25, 0.0025)); // half-way through the 5 ms
    int wrongAfter = 0;
    for (int i = at + 241; i < blockSize; ++i)
        wrongAfter += juce::exactlyEqual (audio.getSample (0, i), 0.25f) ? 0 : 1;
    CHECK (wrongAfter == 0);
}

TEST_CASE ("T-147 in a choke group one sound cuts the others within 10 ms", "[sampler]")
{
    Fixture f;
    const auto openHat = f.add (f.write ("open.wav", constant (0.5f, 4.0)), 46, {{"chokeGroup", 1}});
    f.add (f.write ("closed.wav", constant (0.25f, 4.0)), 42, {{"chokeGroup", 1}});
    f.add (f.write ("crash.wav", constant (0.125f, 4.0)), 49, {{"chokeGroup", 2}});
    f.add (f.write ("kick.wav", constant (0.0625f, 4.0)), 36);
    f.startPlaying();

    f.play (2, {46, 49, 36});
    CHECK (juce::exactlyEqual (lastSample (f.play (1)), 0.6875f));
    // The closed hat cuts only the open one; notes of other groups or of none cut nothing.
    const auto cut = f.play (1, {42});
    CHECK (cut.getSample (0, 0) > 0.9f); // softly
    CHECK (juce::exactlyEqual (lastSample (cut), 0.25f + 0.125f + 0.0625f));
    CHECK (juce::exactlyEqual (lastSample (f.play (1, {36})), 0.25f + 0.125f + 2 * 0.0625f));
    // A sound does not cut itself.
    CHECK (juce::exactlyEqual (lastSample (f.play (1, {42})), 2 * 0.25f + 0.125f + 2 * 0.0625f));

    // Out of the group; sounds of one group on the same key play together.
    f.run ("sampler.updateSound", {{"soundId", openHat}, {"chokeGroup", 0}});
    f.startPlaying();
    f.play (1, {46});
    CHECK (juce::exactlyEqual (lastSample (f.play (1, {42})), 0.75f));
    f.run ("sampler.updateSound", {{"soundId", openHat}, {"chokeGroup", 1}, {"lowNote", 42}});
    f.startPlaying();
    CHECK (isNear (lastSample (f.play (1, {42})), 0.25 + 0.5, 1.0e-3));
}

TEST_CASE ("T-147 AC2 a drum kit of 8 files from C2 has one key per file; past key 127 it is refused",
           "[commands][undo][sampler]")
{
    Fixture f;
    json paths = json::array();
    for (int i = 0; i < 8; ++i)
        paths.push_back (
            f.write ("drum" + juce::String (i) + ".wav", constant (0.1f * static_cast<float> (i + 1), 0.2)));
    f.add (paths[0].get<std::string>(), 20);
    const auto before = f.sounds();
    const auto steps = f.undoSteps();

    const auto kit = f.run ("sampler.addKit", {{"filePaths", paths}}).at ("sounds");
    REQUIRE (kit.size() == 8);
    std::set<std::string> ids;
    for (int i = 0; i < 8; ++i)
    {
        const auto& sound = kit[static_cast<std::size_t> (i)];
        CHECK (sound.at ("name") == "drum" + std::to_string (i));
        for (const auto* field : {"rootNote", "lowNote", "highNote"})
            CHECK (sound.at (field) == 36 + i);
        ids.insert (sound.at ("id").get<std::string>());
    }
    CHECK (ids.size() == 8);
    CHECK (f.sounds().size() == 9);
    CHECK (f.sounds()[0] == before[0]);

    f.startPlaying();
    for (int i = 0; i < 8; ++i)
    {
        f.play (1, {36 + i});
        CHECK (juce::exactlyEqual (lastSample (f.play (1)), 0.1f * static_cast<float> (i + 1)));
        f.play (2, {}, {36 + i});
    }
    CHECK (f.undoSteps() == steps + 1);
    f.call ("edit.undo");
    CHECK (f.sounds() == before);

    const auto error =
        f.refused ("sampler.addKit", {{"filePaths", paths}, {"firstNote", 121}}, ErrorCode::invalidParams);
    CHECK (error.data.at ("path") == "params.filePaths");
    CHECK (error.message.find ("127") != std::string::npos);
    f.refused ("sampler.addKit", {{"filePaths", json::array()}}, ErrorCode::invalidParams);
    CHECK (f.run ("sampler.addKit", {{"filePaths", paths}, {"firstNote", 120}}).at ("sounds")[7].at ("highNote") ==
           127);
}

TEST_CASE ("T-147 AC3 the peaks of a sound match its file", "[commands][sampler]")
{
    Fixture f;
    // Stereo, different in both channels; 1003 samples do not divide evenly.
    juce::AudioBuffer<float> audio (2, 1003);
    juce::Random random (147);
    for (int channel = 0; channel < 2; ++channel)
        for (int i = 0; i < audio.getNumSamples(); ++i)
            audio.setSample (channel, i, (random.nextFloat() * 2.0f - 1.0f) * (channel == 0 ? 0.9f : 0.3f));
    // Gain, pan, start and end are not applied.
    const auto id = f.add (f.write ("noise.wav", audio), 60,
                           {{"gainDb", -12}, {"pan", -1}, {"startSeconds", 0.005}, {"endSeconds", 0.01}});

    for (const auto points : {1, 7, 100, 1003, 2000})
    {
        const auto peaks = f.run ("sampler.getPeaks", {{"soundId", id}, {"points", points}});
        CHECK (peaks.at ("soundId") == id);
        CHECK (peaks.at ("points") == points);
        CHECK (isNear (peaks.at ("lengthSeconds").get<double>(), 1003 / rate, 1.0e-12));
        REQUIRE (peaks.at ("channels").size() == 2);
        int wrong = 0;
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto& shown = peaks.at ("channels")[static_cast<std::size_t> (channel)];
            REQUIRE (shown.at ("min").size() == static_cast<std::size_t> (points));
            REQUIRE (shown.at ("max").size() == static_cast<std::size_t> (points));
            for (int i = 0; i < points; ++i)
            {
                const auto from = std::min (i * 1003 / points, 1002);
                const auto to = std::max (from + 1, (i + 1) * 1003 / points);
                auto low = audio.getSample (channel, from);
                auto high = low;
                for (int sample = from; sample < to; ++sample)
                {
                    low = std::min (low, audio.getSample (channel, sample));
                    high = std::max (high, audio.getSample (channel, sample));
                }
                const auto index = static_cast<std::size_t> (i);
                if (!isNear (shown.at ("min")[index].get<double>(), low, 1.0e-6) ||
                    !isNear (shown.at ("max")[index].get<double>(), high, 1.0e-6))
                    ++wrong;
            }
        }
        INFO (points << " points");
        CHECK (wrong == 0);
    }

    const auto mono = f.add (f.write ("mono.wav", constant (0.5f, 0.1)), 61);
    const auto peaks = f.run ("sampler.getPeaks", {{"soundId", mono}});
    CHECK (peaks.at ("points") == 256);
    REQUIRE (peaks.at ("channels").size() == 1);
    CHECK (peaks.at ("channels")[0].at ("min")[0] == 0.5);
    f.refused ("sampler.getPeaks", {{"soundId", "s99"}}, ErrorCode::notFound);
    f.refused ("sampler.getPeaks", {{"soundId", mono}, {"points", 0}}, ErrorCode::invalidParams);
}

TEST_CASE ("T-147 missing, damaged and MP3 files and wrong values are refused and change nothing",
           "[commands][sampler]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto id = f.add (hit, 40);

    // Every way to give a file: the parameters, and where an error points to.
    struct Way
    {
        const char* command;
        std::string path;
        std::function<json (const std::string&)> params;
    };
    const std::vector<Way> ways{
        {"sampler.addSound", "params.sound.filePath",
         [] (const std::string& file) { return json{{"sound", {{"filePath", file}}}}; }},
        {"sampler.addKit", "params.filePaths[1]",
         [&] (const std::string& file) { return json{{"filePaths", {hit, file}}}; }},
        {"sampler.updateSound", "params.filePath",
         [&] (const std::string& file) { return json{{"soundId", id}, {"filePath", file}}; }},
    };
    const auto mp3 = f.files.file ("song.mp3");
    {
        const auto track = f.call ("project.get").at ("tracks")[0].at ("id");
        const auto clip = f.call ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 2}});
        f.call ("notes.add", {{"clipId", clip.at ("clip").at ("id")},
                              {"notes", json::array ({{{"pitch", 40}, {"start", 0}, {"length", 1}}})}});
        f.call ("export.audio", {{"path", pathOf (mp3)}, {"format", "mp3"}});
    }
    const auto text = f.files.file ("text.wav");
    REQUIRE (text.replaceWithText ("RIFF, but not audio"));
    // A real WAV file that was cut off within its header.
    const auto broken = f.files.file ("broken.wav");
    {
        juce::MemoryBlock bytes;
        REQUIRE (juce::File (juce::String (hit)).loadFileAsData (bytes));
        REQUIRE (broken.replaceWithData (bytes.getData(), 40));
    }
    const auto missing = pathOf (f.files.file ("missing.wav"));

    for (const auto& way : ways)
    {
        INFO (way.command);
        CHECK (f.refused (way.command, way.params (missing), ErrorCode::notFound).data.at ("path") == missing);
        const auto damaged = f.refused (way.command, way.params (pathOf (text)), ErrorCode::invalidParams);
        CHECK (damaged.data.at ("path") == way.path);
        CHECK (f.refused (way.command, way.params (pathOf (broken)), ErrorCode::invalidParams).data.at ("path") ==
               way.path);
        const auto refusedMp3 = f.refused (way.command, way.params (pathOf (mp3)), ErrorCode::invalidParams);
        CHECK (refusedMp3.data.at ("path") == way.path);
        CHECK (refusedMp3.message.find ("MP3 files are not supported") != std::string::npos);
        CHECK (f.refused (way.command, way.params ("hit.wav"), ErrorCode::invalidParams).data.at ("path") == way.path);
    }

    const auto wrong = [&] (json values, const std::string& path)
    {
        values["soundId"] = id;
        CHECK (f.refused ("sampler.updateSound", values, ErrorCode::invalidParams).data.at ("path") == path);
        values.erase ("soundId");
        values["filePath"] = hit;
        if (!values.contains ("lowNote") && !values.contains ("highNote"))
            f.refused ("sampler.addSound", {{"sound", values}}, ErrorCode::invalidParams);
    };
    wrong ({{"lowNote", 41}}, "params.lowNote"); // above the current highNote
    wrong ({{"highNote", 39}}, "params.highNote");
    wrong ({{"startSeconds", 0.5}}, "params.startSeconds");
    wrong ({{"startSeconds", 0.3}, {"endSeconds", 0.3}}, "params.endSeconds");
    wrong ({{"name", "  "}}, "params.name");
    wrong ({{"chokeGroup", 17}}, "params.chokeGroup");
    wrong ({{"pan", 1.5}}, "params.pan");
    CHECK (
        f.refused ("sampler.updateSound", {{"soundId", "s9"}, {"pan", 0}}, ErrorCode::notFound).data.at ("soundId") ==
        "s9");
    f.refused ("sampler.removeSound", {{"soundId", "s9"}}, ErrorCode::notFound);

    // At most 64 samples.
    json many = json::array();
    for (int i = 0; i < 63; ++i)
        many.push_back (hit);
    f.run ("sampler.addKit", {{"filePaths", many}, {"firstNote", 0}});
    f.refused ("sampler.addSound", {{"sound", {{"filePath", hit}}}}, ErrorCode::limitExceeded);
    f.refused ("sampler.addKit", {{"filePaths", {hit}}}, ErrorCode::limitExceeded);
}

TEST_CASE ("T-147 a sound whose stored file is gone can be edited; its peaks report the missing file",
           "[commands][sampler][project]")
{
    Fixture f;
    const auto id = f.add (f.write ("hit.wav", constant (0.25f, 0.5)), 40);
    const auto folder = f.files.file ("gone.vibe");
    f.call ("project.save", {{"path", pathOf (folder)}});
    const auto stored = folder.getChildFile (juce::String (f.sounds()[0].at ("audioFile").get<std::string>()));
    REQUIRE (stored.deleteFile());
    f.call ("project.open", {{"path", pathOf (folder)}});

    const auto error = f.refused ("sampler.getPeaks", {{"soundId", id}}, ErrorCode::ioError);
    CHECK (error.data.at ("path") == pathOf (stored));
    CHECK (error.message.find ("missing") != std::string::npos);
    f.run ("sampler.updateSound", {{"soundId", id}, {"gainDb", -3}, {"endSeconds", 0.4}});
    CHECK (f.sounds()[0].at ("endSeconds") == 0.4);
    f.run ("sampler.updateSound", {{"soundId", id}, {"filePath", pathOf (f.files.file ("hit.wav"))}});
    CHECK (f.run ("sampler.getPeaks", {{"soundId", id}}).at ("lengthSeconds") == 0.5);
}

TEST_CASE ("T-147 sound ids survive save and open and undo, and are not used again", "[commands][sampler][project]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto a = f.add (hit, 40);
    const auto b =
        f.add (hit, 41, {{"pan", 0.3}, {"startSeconds", 0.123456789}, {"endSeconds", 0.4}, {"chokeGroup", 5}});
    const auto c = f.add (hit, 42);
    f.run ("sampler.removeSound", {{"soundId", c}});
    const auto d = f.add (hit, 43);
    CHECK (std::set<std::string>{a, b, c, d}.size() == 4);
    f.run ("sampler.removeSound", {{"soundId", a}});
    const auto saved = f.sounds();
    CHECK (saved[0].at ("id") == b);
    CHECK (saved[1].at ("id") == d);

    const auto folder = f.files.file ("ids.vibe");
    f.call ("project.save", {{"path", pathOf (folder)}});
    f.call ("project.open", {{"path", pathOf (folder)}});
    CHECK (f.sounds() == saved);
    CHECK (f.call ("project.get").at ("dirty") == false);

    // Setting all sounds keeps the ids of those that stay, whatever their order.
    auto swapped =
        json::array ({{{"filePath", hit}, {"lowNote", 90}},
                      {{"filePath", saved[1].at ("audioFile")}, {"rootNote", 43}, {"lowNote", 43}, {"highNote", 43}}});
    swapped.push_back ({{"filePath", hit}});
    const auto set = f.run ("sampler.setSounds", {{"sounds", swapped}}).at ("sounds");
    CHECK (set[1].at ("id") == d);
    CHECK (set[0].at ("id") == b); // the same file
    CHECK (std::set<std::string>{a, b, c, d}.count (set[2].at ("id").get<std::string>()) == 0);
}

TEST_CASE ("T-147 a duplicated track keeps the sound ids; each sampler changes on its own", "[commands][sampler]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto a = f.add (hit, 40);
    f.run ("sampler.removeSound", {{"soundId", f.add (hit, 41)}}); // s2 is used up
    const auto before = f.sounds();

    const auto track = f.call ("project.get").at ("tracks")[0].at ("id");
    f.call ("track.duplicate", {{"trackIds", {track}}});
    const auto tracks = f.call ("project.get").at ("tracks");
    REQUIRE (tracks.size() == 2);
    const auto original = f.sampler;
    const auto copy = tracks[tracks[0].at ("id") == track ? 1 : 0].at ("devices")[0].at ("id").get<std::string>();
    REQUIRE (copy != original);

    f.sampler = copy;
    CHECK (f.sounds() == before);
    f.run ("sampler.updateSound", {{"soundId", a}, {"name", "Copy"}});
    CHECK (f.add (hit, 42) == "s3");
    CHECK (f.sounds()[0].at ("name") == "Copy");

    f.sampler = original;
    CHECK (f.sounds() == before);
    CHECK (f.add (hit, 43) == "s3");
    f.run ("sampler.removeSound", {{"soundId", a}});
    f.sampler = copy;
    CHECK (f.sounds().size() == 2);
    CHECK (f.sounds()[0].at ("id") == a);
}

TEST_CASE ("T-147 version.switch brings back the sound ids of that version", "[commands][versions][sampler]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    f.add (hit, 40);
    const auto removed = f.add (hit, 41);
    f.call ("project.save", {{"path", pathOf (f.files.file ("switch.vibe"))}});
    const auto save = [&] (const char* name)
    { return f.call ("version.save", {{"name", name}}).at ("version").at ("id"); };
    const auto older = f.sounds();
    const auto olderVersion = save ("older");
    f.run ("sampler.removeSound", {{"soundId", removed}});
    CHECK (f.add (hit, 42) == "s3");
    const auto newer = f.sounds();
    const auto newerVersion = save ("newer");

    f.call ("version.switch", {{"id", olderVersion}});
    CHECK (f.sounds() == older);
    f.run ("sampler.updateSound", {{"soundId", removed}, {"name", "Back"}});
    CHECK (f.sounds()[0] == older[0]);
    CHECK (f.sounds()[1].at ("name") == "Back");
    // The older version does not know the id that the newer one gave (ADR T-147-1); within the sampler it is new.
    CHECK (f.add (hit, 43) == "s3");

    f.call ("version.switch", {{"id", newerVersion}});
    CHECK (f.sounds() == newer);
    CHECK (f.add (hit, 44) == "s4");
}

TEST_CASE ("T-147 a project from before sound ids opens unchanged; its sounds keep the ids they are given",
           "[commands][undo][sampler][project]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    f.run ("sampler.addKit", {{"filePaths", {hit, hit, hit}}});
    // The state as an older version saved it.
    auto state = f.plugin().state;
    state.removeProperty ("lastSoundNumber", nullptr);
    for (auto child : state)
        if (child.hasType (tracktion::IDs::SOUND))
            for (const auto* property : {"soundId", "pan", "startSeconds", "endSeconds", "chokeGroup"})
                child.removeProperty (property, nullptr);
    const auto folder = f.files.file ("old.vibe");
    f.call ("project.save", {{"path", pathOf (folder)}});
    f.call ("project.open", {{"path", pathOf (folder)}});

    const auto opened = f.sounds();
    CHECK (f.call ("project.get").at ("dirty") == false);
    REQUIRE (opened.size() == 3);
    for (std::size_t i = 0; i < 3; ++i)
    {
        CHECK (opened[i].at ("id") == "s" + std::to_string (i + 1));
        CHECK (opened[i].at ("pan") == 0.0);
        CHECK (opened[i].at ("startSeconds") == 0.0);
        CHECK_FALSE (opened[i].contains ("endSeconds"));
        CHECK (opened[i].at ("chokeGroup") == 0);
    }

    // Removing the first one does not rename the others; undo and redo keep that.
    f.startPlaying();
    f.play (1, {38}); // the third sound
    f.run ("sampler.removeSound", {{"soundId", "s1"}});
    CHECK (f.sounds() == json::array ({opened[1], opened[2]}));
    CHECK (juce::exactlyEqual (lastSample (f.play (2)), 0.25f));
    f.call ("edit.undo");
    CHECK (f.sounds() == opened);
    f.call ("edit.redo");
    CHECK (f.sounds() == json::array ({opened[1], opened[2]}));
    CHECK (f.add (hit, 50) == "s4");
}

TEST_CASE ("T-147 several sampler commands in a batch are one undo step", "[commands][undo][sampler]")
{
    Fixture f;
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto id = f.add (hit, 40);
    const auto before = f.sounds();
    const auto steps = f.undoSteps();
    f.call (
        "edit.batch",
        {{"commands", json::array ({{{"method", "sampler.addSound"},
                                     {"params", {{"deviceId", f.sampler}, {"sound", {{"filePath", hit}}}}}},
                                    {{"method", "sampler.updateSound"},
                                     {"params", {{"deviceId", f.sampler}, {"soundId", id}, {"chokeGroup", 1}}}}})}});
    CHECK (f.sounds().size() == 2);
    CHECK (f.sounds()[0].at ("chokeGroup") == 1);
    CHECK (f.undoSteps() == steps + 1);
    f.call ("edit.undo");
    CHECK (f.sounds() == before);
}

TEST_CASE ("T-147 changed sounds show in project.get (soundsHash) and in version.diff", "[commands][versions][sampler]")
{
    Fixture f;
    const auto device = [&] { return f.call ("project.get").at ("tracks")[0].at ("devices")[0]; };
    CHECK_FALSE (device().contains ("soundsHash"));
    const auto hit = f.write ("hit.wav", constant (0.25f, 0.5));
    const auto other = f.write ("other.wav", constant (0.125f, 0.5));
    const auto a = f.add (hit, 40);
    const auto b = f.add (hit, 41);
    f.call ("project.save", {{"path", pathOf (f.files.file ("diff.vibe"))}});
    f.call ("version.save", {{"name", "base"}});
    const auto hash = device().at ("soundsHash");

    f.run ("sampler.updateSound",
           {{"soundId", a}, {"filePath", other}, {"name", "New"}, {"pan", 0.5}, {"endSeconds", 0.25}});
    CHECK (device().at ("soundsHash") != hash);
    f.call ("edit.undo");
    CHECK (device().at ("soundsHash") == hash);
    f.call ("edit.redo");
    f.run ("sampler.removeSound", {{"soundId", b}});
    const auto c = f.add (hit, 50);

    const auto version = f.call ("version.list").at ("versions")[0].at ("id");
    const auto diff = f.call ("version.diff", {{"from", version}, {"to", "current"}});
    INFO (diff.dump (2));
    std::vector<std::string> found;
    for (const auto& change : diff.at ("changes"))
    {
        CHECK (change.at ("deviceId") == f.sampler);
        found.push_back (change.at ("kind").get<std::string>() + ":" + change.value ("property", std::string()) + ":" +
                         change.at ("soundId").get<std::string>());
    }
    CHECK (found == std::vector<std::string>{"samplerSoundRemoved::" + b, "samplerSoundChanged:audioFile:" + a,
                                             "samplerSoundChanged:name:" + a, "samplerSoundChanged:pan:" + a,
                                             "samplerSoundChanged:endSeconds:" + a, "samplerSoundAdded::" + c});
    CHECK (diff.at ("summary") ==
           "1 sample added to a sampler, 1 sample removed from a sampler, 4 sampler sample changes.");
}
