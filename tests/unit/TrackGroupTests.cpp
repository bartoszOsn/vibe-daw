// T-122: track groups (track.group, track.ungroup, parentId).
// AC1: a group with an effect at -6 dB renders like the same effect and gain on the sum of its tracks.
// AC2: mute and solo of groups and of tracks inside them (as Ableton Live).
// AC3: grouping and ungrouping keep the tracks' contents and ids; one undo step each; save/open.
// AC4: a project saved by the MVP opens unchanged (fixtures/mvp).
// Also: indexes, nesting, validation, and the commands that do not support groups yet (T-123) refuse them.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double renderRate = 48000.0;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    pumpMessageLoop (5);
    return result.value();
}

/** The command fails with invalid_params at `path` and changes nothing. */
void checkRefused (CommandDispatcher& dispatcher, std::string_view method, const json& params, const std::string& path)
{
    const auto before = call (dispatcher, "project.get");
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path") == path);
    CHECK (call (dispatcher, "project.get") == before);
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

float peakOf (const juce::AudioBuffer<float>& buffer)
{
    return buffer.getMagnitude (0, buffer.getNumSamples());
}

float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float diff = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    return diff;
}

/** A new project; audio tracks get a 0.5 s sine clip of their own frequency (amplitude 0.25). */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};

    Fixture() { call (dispatcher, "project.new"); }

    json run (std::string_view method, const json& params = json::object())
    {
        return call (dispatcher, method, params);
    }

    std::string createTrack (const std::string& kind, const std::string& name)
    {
        return run ("track.create", {{"kind", kind}, {"name", name}}).at ("track").at ("id").get<std::string>();
    }

    std::string sineTrack (const std::string& name, double frequency)
    {
        const auto id = createTrack ("audio", name);
        const auto wav = testEngine.tempDir().file (juce::String (name) + ".wav");
        REQUIRE (
            vibe::test::writeWav (wav, vibe::test::sineBuffer (0.5, frequency, renderRate, 1, 0.25f), renderRate, 32));
        run ("clip.importAudio", {{"trackId", id}, {"filePath", pathOf (wav)}, {"start", 0}});
        return id;
    }

    std::string group (const std::vector<std::string>& ids, const std::string& name = "Bus")
    {
        return run ("track.group", {{"trackIds", ids}, {"name", name}}).at ("group").at ("id").get<std::string>();
    }

    void compressor (const std::string& trackId)
    {
        const auto device = run ("device.addEffect", {{"trackId", trackId}, {"pluginId", "compressor"}});
        run ("device.setParameter",
             {{"deviceId", device.at ("device").at ("id")}, {"parameterId", "threshold"}, {"value", -30.0}});
    }

    json track (const std::string& id)
    {
        const auto tracks = run ("track.list").at ("tracks");
        const auto found =
            std::find_if (tracks.begin(), tracks.end(), [&id] (const json& t) { return t.at ("id") == id; });
        REQUIRE (found != tracks.end());
        return *found;
    }

    /** The tracks as "name" or "parent/name", top to bottom. */
    std::vector<std::string> outline()
    {
        const auto tracks = run ("track.list").at ("tracks");
        std::vector<std::string> result;
        for (const auto& t : tracks)
        {
            std::string prefix;
            for (const auto& other : tracks)
                if (t.contains ("parentId") && other.at ("id") == t.at ("parentId"))
                    prefix = other.at ("name").get<std::string>() + "/";
            result.push_back (prefix + t.at ("name").get<std::string>());
        }
        return result;
    }

    std::string lastUndo() { return run ("edit.getHistory").value ("undoDescription", std::string()); }

    /** The first 0.25 s of the master. */
    juce::AudioBuffer<float> render()
    {
        const vibe::test::TempDir folder;
        const auto file = folder.file ("render.wav");
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (0.25));
        const auto result = vibe::renderToWav (*dispatcher.context().project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        pumpMessageLoop (5);
        return buffer;
    }
};

using Outline = std::vector<std::string>;
} // namespace

TEST_CASE ("T-122 AC1 a group with an effect at -6 dB renders like the same effect and gain on the sum of its tracks",
           "[tracks][groups][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto dry = f.render();

    // Reference: the effect and the gain on the master, which gets the sum of the tracks. (A compressor is not
    // linear: on each track by itself it gives another result, checked below.)
    f.compressor ("master");
    f.run ("mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -6.0}});
    const auto expected = f.render();
    REQUIRE (peakOf (expected) > 0.05f);
    REQUIRE (maxDifference (expected, dry) > 0.05f);
    for (int i = 0; i < 3; ++i) // volume, threshold, effect
        f.run ("edit.undo");
    REQUIRE (maxDifference (f.render(), dry) < 1.0e-6f);

    const auto group = f.group ({a, b});
    CHECK (maxDifference (f.render(), dry) < 1.0e-6f); // a new group is neutral
    f.compressor (group);
    f.run ("mixer.setVolume", {{"trackId", group}, {"volumeDb", -6.0}});
    const auto grouped = f.render();
    CHECK (maxDifference (grouped, expected) < 1.0e-5f);
    CHECK (f.track (group).at ("devices").size() == 1);

    SECTION ("the effect on each track instead sounds different")
    {
        f.run ("track.ungroup", {{"trackId", group}});
        CHECK (maxDifference (f.render(), dry) < 1.0e-6f); // the group's effect and gain went with it
        for (const auto& id : {a, b})
        {
            f.compressor (id);
            f.run ("mixer.setVolume", {{"trackId", id}, {"volumeDb", -6.0}});
        }
        CHECK (maxDifference (f.render(), expected) > 0.01f);
    }

    SECTION ("in a nested group the levels of both groups apply")
    {
        const auto outer = f.group ({group}, "Outer");
        f.run ("mixer.setVolume", {{"trackId", outer}, {"volumeDb", -20.0}});
        auto quieter = expected;
        quieter.applyGain (0.1f);
        CHECK (maxDifference (f.render(), quieter) < 1.0e-5f);
    }

    SECTION ("pan and automation of the group")
    {
        f.run ("mixer.setPan", {{"trackId", group}, {"pan", 1.0}});
        CHECK (f.render().getMagnitude (0, 0, 12000) < 1.0e-6f);
        f.run ("automation.setPoints",
               {{"trackId", group}, {"target", "volume"}, {"points", {{{"beat", 0}, {"value", -100}}}}});
        CHECK (f.track (group).at ("automation").size() == 1);
        CHECK (peakOf (f.render()) < 1.0e-6f);
    }
}

TEST_CASE ("T-122 AC2 muting a group silences its tracks and their sends", "[tracks][groups][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    const auto room = f.createTrack ("return", "Room");
    f.run ("send.add", {{"trackId", a}, {"returnTrackId", room}});

    const auto mute = [&f] (const std::string& id, bool muted)
    { f.run ("track.setMute", {{"trackId", id}, {"muted", muted}}); };

    mute (a, true);
    mute (b, true);
    const auto onlyC = f.render();
    REQUIRE (peakOf (onlyC) > 0.2f);
    mute (a, false);
    mute (b, false);
    const auto all = f.render();

    const auto group = f.group ({a, b});
    CHECK (maxDifference (f.render(), all) < 1.0e-6f); // incl. the send of A

    mute (group, true);
    CHECK (maxDifference (f.render(), onlyC) < 1.0e-6f);
    CHECK (f.track (group).at ("muted") == true);
    CHECK (f.track (a).at ("muted") == false); // its own mute is untouched

    // Ungrouping a muted group makes its tracks audible at once, undo silences them again (no message loop between).
    REQUIRE (f.dispatcher.dispatch ("track.ungroup", {{"trackId", group}}).ok());
    CHECK (maxDifference (f.render(), all) < 1.0e-6f);
    REQUIRE (f.dispatcher.dispatch ("edit.undo", json::object()).ok());
    CHECK (maxDifference (f.render(), onlyC) < 1.0e-6f);

    // A muted outer group silences the inner one.
    mute (group, false);
    const auto outer = f.group ({group}, "Outer");
    mute (outer, true);
    CHECK (maxDifference (f.render(), onlyC) < 1.0e-6f);
}

TEST_CASE ("T-122 AC2 soloing a group or a track inside it plays what Ableton Live plays", "[tracks][groups][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    const auto room = f.createTrack ("return", "Room");
    f.run ("send.add", {{"trackId", a}, {"returnTrackId", room}, {"levelDb", -6.0}});

    /** What plays with exactly these tracks unmuted. */
    const auto renderOnly = [&] (const std::vector<std::string>& audible)
    {
        std::vector<std::string> muted;
        for (const auto& id : {a, b, c})
            if (std::find (audible.begin(), audible.end(), id) == audible.end())
                muted.push_back (id);
        for (const auto& id : muted)
            f.run ("track.setMute", {{"trackId", id}, {"muted", true}});
        auto result = f.render();
        for (const auto& id : muted)
            f.run ("track.setMute", {{"trackId", id}, {"muted", false}});
        return result;
    };
    const auto solo = [&f] (const std::string& id, bool soloed)
    { f.run ("track.setSolo", {{"trackId", id}, {"soloed", soloed}}); };

    const auto onlyA = renderOnly ({a});
    const auto onlyB = renderOnly ({b});
    const auto aAndB = renderOnly ({a, b});
    const auto onlyC = renderOnly ({c});
    const auto aAndC = renderOnly ({a, c});
    REQUIRE (maxDifference (onlyA, aAndB) > 0.1f);

    const auto group = f.group ({a, b});

    solo (group, true); // all tracks of the group (and the return of A's send), nothing else
    CHECK (maxDifference (f.render(), aAndB) < 1.0e-6f);
    CHECK (f.track (a).at ("soloed") == false);
    f.run ("track.setMute", {{"trackId", a}, {"muted", true}}); // a muted track stays silent
    CHECK (maxDifference (f.render(), onlyB) < 1.0e-6f);
    f.run ("track.setMute", {{"trackId", a}, {"muted", false}});
    solo (group, false);

    solo (a, true); // the track through its group, without the other track of the group
    CHECK (maxDifference (f.render(), onlyA) < 1.0e-6f);
    solo (c, true);
    CHECK (maxDifference (f.render(), aAndC) < 1.0e-6f);
    solo (a, false); // a track outside: the group is silent
    CHECK (maxDifference (f.render(), onlyC) < 1.0e-6f);
    solo (c, false);

    solo (a, true);
    f.run ("mixer.setVolume", {{"trackId", group}, {"volumeDb", -20.0}}); // the group's fader applies
    auto quieter = f.render();
    CHECK (peakOf (quieter) < 0.9f * peakOf (onlyA));
    f.run ("mixer.setVolume", {{"trackId", group}, {"volumeDb", 0.0}});
    f.run ("track.setMute", {{"trackId", group}, {"muted", true}}); // and so does its mute
    CHECK (peakOf (f.render()) < 1.0e-6f);
    f.run ("track.setMute", {{"trackId", group}, {"muted", false}});
    solo (group, true); // group and track both soloed: the whole group (decision T-122-2)
    CHECK (maxDifference (f.render(), aAndB) < 1.0e-6f);
    solo (group, false);

    // Nested: solo inside the inner group, or of the outer group.
    const auto outer = f.group ({group, c}, "Outer");
    CHECK (maxDifference (f.render(), onlyA) < 1.0e-6f);
    solo (a, false);
    solo (group, true);
    CHECK (maxDifference (f.render(), aAndB) < 1.0e-6f);
    solo (group, false);
    solo (outer, true);
    CHECK (maxDifference (f.render(), renderOnly ({a, b, c})) < 1.0e-6f);
}

TEST_CASE ("T-122 AC3 grouping and ungrouping keep everything on the tracks, one undo step each, and survive save/open",
           "[tracks][groups][undo][project]")
{
    Fixture f;
    const auto lead = f.createTrack ("midi", "Lead");
    const auto drums = f.sineTrack ("Drums", 440.0);
    const auto bass = f.createTrack ("midi", "Bass");
    const auto room = f.createTrack ("return", "Room");

    f.run ("device.addInstrument", {{"trackId", lead}});
    f.compressor (lead);
    const auto clip = f.run ("clip.createMidi", {{"trackId", lead}, {"start", 0}, {"length", 4}}).at ("clip").at ("id");
    f.run ("notes.add", {{"clipId", clip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 1}}}}});
    f.run ("send.add", {{"trackId", lead}, {"returnTrackId", room}, {"levelDb", -9.0}, {"preFader", true}});
    f.run ("automation.setPoints", {{"trackId", lead},
                                    {"target", "volume"},
                                    {"points", {{{"beat", 0}, {"value", -20}}, {{"beat", 4}, {"value", 0}}}}});
    f.run ("automation.setPoints",
           {{"trackId", lead}, {"target", "send:" + room}, {"points", {{{"beat", 1}, {"value", -3}}}}});
    f.run ("mixer.setPan", {{"trackId", drums}, {"pan", 0.5}});
    f.run ("track.setMonitor", {{"trackId", drums}, {"monitor", "off"}});

    const auto ungrouped = f.run ("project.get");
    const auto ungroupedSound = f.render();
    // The original track objects (with their running plugins) stay, they are not recreated.
    const auto* leadObject = vibe::model::findTrack (f.dispatcher.context().project()->edit(), lead);

    /** The tracks except groups, without parentId: equal before and after. */
    const auto contents = [&f]
    {
        json result = json::array();
        const auto tracks = f.run ("track.list").at ("tracks");
        for (auto t : tracks)
        {
            if (t.at ("kind") == "group")
                continue;
            t.erase ("parentId");
            result.push_back (t);
        }
        return result;
    };
    const auto sorted = [] (json list)
    {
        std::sort (list.begin(), list.end(), [] (const json& x, const json& y) { return x.at ("id") < y.at ("id"); });
        return list;
    };
    const auto originals = sorted (contents());

    // Not neighbours, given bottom first: the group takes the topmost place and keeps the display order.
    const auto result = f.run ("track.group", {{"trackIds", {bass, lead, bass}}});
    const auto group = result.at ("group").at ("id").get<std::string>();
    CHECK (result.at ("group").at ("name") == "Group 1");
    CHECK (result.at ("group").at ("kind") == "group");
    CHECK_FALSE (result.at ("group").contains ("parentId"));
    CHECK (result.at ("tracks") == f.run ("project.get").at ("tracks"));
    CHECK (f.outline() == Outline{"Group 1", "Group 1/Lead", "Group 1/Bass", "Drums", "Room"});
    CHECK (f.track (lead).at ("parentId") == group);
    CHECK (sorted (contents()) == originals);
    CHECK (vibe::model::findTrack (f.dispatcher.context().project()->edit(), lead) == leadObject);
    CHECK (maxDifference (f.render(), ungroupedSound) < 1.0e-5f);
    const auto groupedState = f.run ("project.get");

    CHECK (f.run ("edit.undo").at ("description") == "track.group");
    CHECK (f.run ("project.get") == ungrouped);
    CHECK (maxDifference (f.render(), ungroupedSound) < 1.0e-5f);
    f.run ("edit.redo");
    CHECK (f.run ("project.get") == groupedState);
    CHECK (maxDifference (f.render(), ungroupedSound) < 1.0e-5f);

    // The group's own state, and editing grouped tracks.
    f.compressor (group);
    f.run ("mixer.setVolume", {{"trackId", group}, {"volumeDb", -3.0}});
    f.run ("track.rename", {{"trackId", group}, {"name", "Synths"}});
    f.run ("automation.setPoints",
           {{"trackId", group}, {"target", "pan"}, {"points", {{{"beat", 0}, {"value", 0.5}}}}});
    f.run ("notes.add", {{"clipId", clip}, {"notes", {{{"pitch", 64}, {"start", 1}, {"length", 1}}}}});
    const auto edited = f.run ("project.get").at ("tracks");
    const auto editedSound = f.render();
    const auto editedContents = sorted (contents());

    const auto file = f.testEngine.tempDir().file ("Groups.vibe");
    f.run ("project.save", {{"path", pathOf (file)}});
    f.run ("project.new");
    f.run ("project.open", {{"path", pathOf (file)}});
    CHECK (f.run ("project.get").at ("tracks") == edited);
    CHECK (f.run ("project.get").at ("dirty") == false);
    CHECK (maxDifference (f.render(), editedSound) < 1.0e-5f);

    f.run ("track.ungroup", {{"trackId", group}});
    CHECK (f.outline() == Outline{"Lead", "Bass", "Drums", "Room"});
    CHECK (sorted (contents()) == editedContents);
    CHECK_FALSE (f.track (lead).contains ("parentId"));
    CHECK (f.run ("edit.undo").at ("description") == "track.ungroup");
    CHECK (f.run ("project.get").at ("tracks") == edited);
    CHECK (maxDifference (f.render(), editedSound) < 1.0e-5f);
    f.run ("edit.redo");
    f.run ("project.save");
    f.run ("project.open", {{"path", pathOf (file)}});
    CHECK (f.outline() == Outline{"Lead", "Bass", "Drums", "Room"});
    CHECK (sorted (contents()) == editedContents);
}

TEST_CASE ("T-122 AC4 a project saved by the MVP opens unchanged", "[tracks][groups][project]")
{
    Fixture f;
    const juce::File fixtures (juce::String::fromUTF8 (VIBE_FIXTURES_DIR));
    const auto saved =
        json::parse (fixtures.getChildFile ("mvp").getChildFile ("project.get.json").loadFileAsString().toStdString());
    const auto folder = f.testEngine.tempDir().file ("Mvp.vibe"); // a copy: opening must not touch the fixture
    REQUIRE (fixtures.getChildFile ("mvp").getChildFile ("Mvp.vibe").copyDirectoryTo (folder));

    const auto withoutPath = [] (json project)
    {
        CHECK (project.at ("dirty") == false);
        project.erase ("path");
        project.erase ("dirty");
        return project;
    };
    f.run ("project.open", {{"path", pathOf (folder)}});
    CHECK (withoutPath (f.run ("project.get")) == saved);
    CHECK (peakOf (f.render()) > 0.01f);

    f.run ("project.save");
    f.run ("project.open", {{"path", pathOf (folder)}});
    CHECK (withoutPath (f.run ("project.get")) == saved);
}

TEST_CASE ("T-122 nested groups, order and moves inside a group", "[tracks][groups]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    const auto b = f.createTrack ("audio", "B");
    const auto c = f.createTrack ("midi", "C");
    const auto d = f.createTrack ("midi", "D");
    const auto inner = f.group ({b, c}, "In");
    CHECK (f.outline() == Outline{"A", "In", "In/B", "In/C", "D"});
    const auto outer = f.group ({inner, d}, "Out");
    CHECK (f.outline() == Outline{"A", "Out", "Out/In", "In/B", "In/C", "Out/D"});

    // A group inside a group: again neutral for the ids; ungrouping puts the tracks into the enclosing group.
    const auto nestedOnce = f.run ("project.get");
    f.run ("track.ungroup", {{"trackId", inner}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/B", "Out/C", "Out/D"});
    f.run ("edit.undo");
    CHECK (f.run ("project.get") == nestedOnce);

    // track.move within the group, also to its end; index counts all tracks.
    f.run ("track.move", {{"trackId", b}, {"index", 4}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/In", "In/C", "In/B", "Out/D"});
    f.run ("track.move", {{"trackId", b}, {"index", 3}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/In", "In/B", "In/C", "Out/D"});
    f.run ("track.move", {{"trackId", d}, {"index", 2}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/D", "Out/In", "In/B", "In/C"});
    f.run ("track.move", {{"trackId", d}, {"index", 5}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/In", "In/B", "In/C", "Out/D"});
    // A track outside moves past the whole group.
    f.run ("track.move", {{"trackId", a}, {"index", 5}});
    CHECK (f.outline() == Outline{"Out", "Out/In", "In/B", "In/C", "Out/D", "A"});
    f.run ("track.move", {{"trackId", a}, {"index", 0}});
    CHECK (f.lastUndo() == "track.move");
    CHECK (f.outline() == Outline{"A", "Out", "Out/In", "In/B", "In/C", "Out/D"});

    // T-123: into, out of and with a group.
    checkRefused (f.dispatcher, "track.move", {{"trackId", a}, {"index", 1}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", a}, {"index", 3}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", b}, {"index", 0}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", b}, {"index", 5}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", inner}, {"index", 0}}, "params.trackId");
    checkRefused (f.dispatcher, "track.move", {{"trackId", outer}, {"index", 0}}, "params.trackId");

    // A new track joins the group of the track it is placed in front of.
    f.run ("track.create", {{"kind", "audio"}, {"name", "New"}, {"index", 4}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/In", "In/B", "In/New", "In/C", "Out/D"});
    f.run ("track.create", {{"kind", "audio"}, {"name", "Last"}, {"index", 7}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/In", "In/B", "In/New", "In/C", "Out/D", "Last"});
    checkRefused (f.dispatcher, "track.create", {{"kind", "return"}, {"index", 4}}, "params.index");
    f.run ("track.create", {{"kind", "return"}, {"name", "Room"}, {"index", 1}});
    CHECK (f.outline() == Outline{"A", "Room", "Out", "Out/In", "In/B", "In/New", "In/C", "Out/D", "Last"});

    // Deleting grouped tracks; an emptied group stays, silent, and can be ungrouped.
    const auto before = f.run ("project.get");
    f.run ("track.delete", {{"trackId", d}});
    CHECK (f.outline() == Outline{"A", "Room", "Out", "Out/In", "In/B", "In/New", "In/C", "Last"});
    f.run ("edit.undo");
    CHECK (f.run ("project.get") == before);
    const auto single = f.createTrack ("audio", "Single");
    const auto emptied = f.group ({single}, "Empty");
    f.run ("track.delete", {{"trackId", single}});
    CHECK (f.track (emptied).at ("kind") == "group");
    CHECK (peakOf (f.render()) < 1.0e-6f);
    f.run ("track.ungroup", {{"trackId", emptied}});
    CHECK (f.run ("track.list").at ("tracks").size() == before.at ("tracks").size());
}

TEST_CASE ("T-122 track.move puts a track exactly at the index or refuses, for every track and index of nested groups",
           "[tracks][groups]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    const auto x = f.createTrack ("audio", "x");
    const auto h1 = f.createTrack ("midi", "h1");
    const auto h2 = f.createTrack ("audio", "h2");
    const auto y = f.createTrack ("midi", "y");
    f.createTrack ("audio", "Z");
    const auto inner = f.group ({h1, h2}, "H");
    f.group ({x, inner, y}, "G");
    REQUIRE (f.outline() == Outline{"A", "G", "G/x", "G/H", "H/h1", "H/h2", "G/y", "Z"});

    SECTION ("the nested group in the middle of its group")
    {
        // Review finding 1: between the tracks of H, relative to the whole list.
        for (const int index : {4, 3})
            checkRefused (f.dispatcher, "track.move", {{"trackId", x}, {"index", index}}, "params.index");
        for (const int index : {4, 5})
            checkRefused (f.dispatcher, "track.move", {{"trackId", y}, {"index", index}}, "params.index");
    }
    SECTION ("the nested group at the end of its group")
    {
        f.run ("track.move", {{"trackId", y}, {"index", 2}});
        REQUIRE (f.outline() == Outline{"A", "G", "G/y", "G/x", "G/H", "H/h1", "H/h2", "Z"});
    }
    SECTION ("the nested group at the start of its group, which ends the project")
    {
        f.run ("track.move", {{"trackId", x}, {"index", 6}});
        f.run ("track.move", {{"trackId", a}, {"index", 0}});
        f.run ("track.delete", {{"trackId", f.run ("track.list").at ("tracks").back().at ("id")}});
        REQUIRE (f.outline() == Outline{"A", "G", "G/H", "H/h1", "H/h2", "G/y", "G/x"});
    }

    const auto before = f.run ("project.get");
    const auto tracks = before.at ("tracks").get<std::vector<json>>();
    const auto parentOf = [] (const json& track) { return track.value ("parentId", std::string()); };
    const auto count = static_cast<int> (tracks.size());
    int moved = 0;
    int refused = 0;
    for (int from = 0; from < count; ++from)
    {
        const auto& track = tracks[static_cast<std::size_t> (from)];
        const auto parent = parentOf (track);
        const bool isGroup = track.at ("kind") == "group";
        auto others = tracks;
        others.erase (others.begin() + from);

        // Where the track can go: in front of each track with the same parent, or behind all that is in the parent.
        std::vector<int> allowed{from};
        std::vector<std::string> inParent{parent};
        int end = 0;
        for (int i = 0; i < count - 1; ++i)
        {
            const auto& other = others[static_cast<std::size_t> (i)];
            if (parentOf (other) == parent && !isGroup)
                allowed.push_back (i);
            if (other.at ("id") == parent)
                end = i + 1;
            if (std::find (inParent.begin(), inParent.end(), parentOf (other)) != inParent.end())
            {
                inParent.push_back (other.at ("id").get<std::string>());
                end = i + 1;
            }
        }
        if (!isGroup)
            allowed.push_back (end);

        for (int index = 0; index < count; ++index)
        {
            const json params{{"trackId", track.at ("id")}, {"index", index}};
            INFO (track.at ("name") << " from " << from << " to " << index);
            if (std::find (allowed.begin(), allowed.end(), index) == allowed.end())
            {
                checkRefused (f.dispatcher, "track.move", params, isGroup ? "params.trackId" : "params.index");
                ++refused;
                continue;
            }
            auto expected = others; // the same tracks with the same parents, only this one at `index`
            expected.insert (expected.begin() + index, track);
            CHECK (f.run ("track.move", params).at ("tracks") == json (expected));
            CHECK (f.run ("track.list").at ("tracks") == json (expected));
            if (index != from)
                f.run ("edit.undo");
            REQUIRE (f.run ("project.get") == before);
            ++moved;
        }
    }
    CHECK (moved > count); // more than the moves to where the track already is
    CHECK (refused > count);
}

TEST_CASE ("T-122 track.group and track.ungroup validate their params", "[tracks][groups][commands]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = f.createTrack ("midi", "A");
    const auto b = f.createTrack ("audio", "B");
    const auto room = f.createTrack ("return", "Room");
    const auto group = f.group ({a});

    checkRefused (d, "track.group", {{"trackIds", json::array()}}, "params.trackIds");
    checkRefused (d, "track.group", {{"trackIds", {b, room}}}, "params.trackIds[1]");
    checkRefused (d, "track.group", {{"trackIds", {"master"}}}, "params.trackIds[0]");
    checkRefused (d, "track.group", {{"trackIds", {b, a}}}, "params.trackIds[1]");     // not in the same group
    checkRefused (d, "track.group", {{"trackIds", {group, a}}}, "params.trackIds[1]"); // a group and its own track
    for (const auto* name : {" ", "Track 1", "Folder 2", "submix 3"})
    {
        checkRefused (d, "track.group", {{"trackIds", {b}}, {"name", name}}, "params.name");
        checkRefused (d, "track.rename", {{"trackId", group}, {"name", name}}, "params.name");
    }
    f.run ("track.rename", {{"trackId", b}, {"name", "Folder 2"}}); // reserved for groups only
    CHECK (f.track (b).at ("name") == "Folder 2");
    checkRefused (d, "track.ungroup", {{"trackId", a}}, "params.trackId");
    checkRefused (d, "track.ungroup", {{"trackId", "master"}}, "params.trackId");
    checkRefused (d, "track.create", {{"kind", "group"}}, "params.kind");
    for (const auto& [method, params] : {std::pair<std::string, json>{"track.group", {{"trackIds", {"nope"}}}},
                                         std::pair<std::string, json>{"track.ungroup", {{"trackId", "nope"}}}})
    {
        const auto result = d.dispatch (method, params);
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::trackNotFound);
    }
}

TEST_CASE ("T-122 commands that do not support groups yet refuse them", "[tracks][groups][commands]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = f.sineTrack ("A", 440.0);
    const auto midi = f.createTrack ("midi", "M");
    const auto room = f.createTrack ("return", "Room");
    const auto group = f.group ({a, midi});
    const auto clip = f.track (a).at ("clips").at (0).at ("id");

    checkRefused (d, "track.delete", {{"trackId", group}}, "params.trackId");
    checkRefused (d, "send.add", {{"trackId", group}, {"returnTrackId", room}}, "params.trackId");
    checkRefused (d, "send.add", {{"trackId", a}, {"returnTrackId", group}}, "params.returnTrackId");
    checkRefused (d, "device.addInstrument", {{"trackId", group}}, "params.trackId");
    checkRefused (d, "track.setInput", {{"trackId", group}}, "params.trackId");
    checkRefused (d, "track.setMonitor", {{"trackId", group}, {"monitor", "in"}}, "params.trackId");
    checkRefused (d, "track.setArmed", {{"trackId", group}, {"armed", true}}, "params.trackId");
    checkRefused (d, "clip.createMidi", {{"trackId", group}, {"start", 0}, {"length", 4}}, "params.trackId");
    checkRefused (d, "clip.move", {{"clipId", clip}, {"trackId", group}, {"start", 0}}, "params.trackId");
    checkRefused (d, "analysis.analyze", {{"target", "tracks"}, {"trackIds", {a, group}}}, "params.trackIds[1]");
    const auto rendered = vibe::analysis::renderForAnalysis (
        *d.context().project(), vibe::analysis::AnalysisTarget::tracks ({group}), 0.0, 1.0);
    CHECK (rendered.error == vibe::analysis::AnalysisRenderError::invalidTarget);
}

TEST_CASE ("T-122 analysing a grouped track renders it as it goes into the group", "[tracks][groups][analysis]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    const auto analyse = [&f] (const std::vector<std::string>& ids)
    {
        auto result = vibe::analysis::renderForAnalysis (*f.dispatcher.context().project(),
                                                         vibe::analysis::AnalysisTarget::tracks (ids), 0.0, 0.5);
        INFO (result.message);
        REQUIRE (result.ok());
        return std::move (result.audio);
    };
    const auto aAndC = analyse ({a, c});
    REQUIRE (peakOf (aAndC) > 0.3f);

    const auto inner = f.group ({a, b}, "In");
    const auto outer = f.group ({inner}, "Out");
    f.run ("mixer.setVolume", {{"trackId", inner}, {"volumeDb", -20.0}});
    f.run ("track.setMute", {{"trackId", outer}, {"muted", true}});
    CHECK (maxDifference (analyse ({a, c}), aAndC) < 1.0e-6f);
}

TEST_CASE ("T-122 version.diff lists a new group", "[tracks][groups][versions]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    f.run ("project.save", {{"path", pathOf (f.testEngine.tempDir().file ("Diff.vibe"))}});
    const auto version = f.run ("version.save", {{"name", "before"}}).at ("version").at ("id");
    f.group ({a}, "Synths");
    const auto diff = f.run ("version.diff", {{"from", version}, {"to", "current"}});
    REQUIRE (diff.at ("changes").size() == 1);
    CHECK (diff.at ("changes").at (0).at ("kind") == "trackAdded");
    CHECK (diff.at ("changes").at (0).at ("description") == "Track \"Synths\" (group) added");
}

TEST_CASE ("T-122 the arm state of a grouped track is not saved", "[tracks][groups][project]")
{
    Fixture f;
    const auto a = f.createTrack ("audio", "A");
    const auto inner = f.group ({a}, "In");
    f.group ({inner}, "Out");
    auto* track = vibe::model::findTrack (f.dispatcher.context().project()->edit(), a);
    REQUIRE (track != nullptr);
    track->state.setProperty ("vibeArmed", true, nullptr);
    const auto folder = f.testEngine.tempDir().file ("Armed.vibe");
    f.run ("project.save", {{"path", pathOf (folder)}});
    const auto xml = folder.getChildFile ("project.tracktionedit").loadFileAsString();
    CHECK (xml.contains ("FOLDERTRACK"));
    CHECK_FALSE (xml.contains ("vibeArmed"));
}
