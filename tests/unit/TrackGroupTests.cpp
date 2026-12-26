// T-122: track groups (track.group, track.ungroup, parentId). T-123: groups in every track feature (second half).
// AC1: a group with an effect at -6 dB renders like the same effect and gain on the sum of its tracks.
// AC2: mute and solo of groups and of tracks inside them (as Ableton Live).
// AC3: grouping and ungrouping keep the tracks' contents and ids; one undo step each; save/open.
// AC4: a project saved by the MVP opens unchanged (fixtures/mvp).
// Also: indexes, nesting, validation, and the commands for things a group does not have refuse it.
// T-123 AC1: track.move into, out of and with a group; track.delete of a group.
// T-123 AC2: analysis.analyze and export.audio of a group, group meters. AC3: group automation and sends.
// T-123 AC4: version.diff of groups.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <thread>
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

    explicit Fixture (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : testEngine (audioDevice)
    {
        call (dispatcher, "project.new");
    }

    json run (std::string_view method, const json& params = json::object())
    {
        return call (dispatcher, method, params);
    }

    std::string createTrack (const std::string& kind, const std::string& name)
    {
        return run ("track.create", {{"kind", kind}, {"name", name}}).at ("track").at ("id").get<std::string>();
    }

    std::string sineTrack (const std::string& name, double frequency, double seconds = 0.5)
    {
        const auto id = createTrack ("audio", name);
        const auto wav = testEngine.tempDir().file (juce::String (name) + ".wav");
        REQUIRE (vibe::test::writeWav (wav, vibe::test::sineBuffer (seconds, frequency, renderRate, 1, 0.25f),
                                       renderRate, 32));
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
    auto saved =
        json::parse (fixtures.getChildFile ("mvp").getChildFile ("project.get.json").loadFileAsString().toStdString());
    // T-136: devices say since then whether they have a sidechain input; here that is the compressor on the master.
    auto& compressor = saved.at ("master").at ("devices").at (0);
    REQUIRE (compressor.at ("pluginId") == "compressor");
    compressor["supportsSidechain"] = true;
    saved["keyChanges"] = json::array(); // T-129: a project from before keys has none
    const auto folder = f.testEngine.tempDir().file ("Mvp.vibe"); // a copy: opening must not touch the fixture
    REQUIRE (fixtures.getChildFile ("mvp").getChildFile ("Mvp.vibe").copyDirectoryTo (folder));

    const auto withoutPath = [] (json project)
    {
        CHECK (project.at ("dirty") == false);
        project.erase ("path");
        project.erase ("audioFolder");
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

    // Without parentId a track stays in its group (T-123).
    checkRefused (f.dispatcher, "track.move", {{"trackId", a}, {"index", 1}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", a}, {"index", 3}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", b}, {"index", 0}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", b}, {"index", 5}}, "params.index");
    checkRefused (f.dispatcher, "track.move", {{"trackId", inner}, {"index", 0}}, "params.index");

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

namespace
{
using Tracks = std::vector<json>;

/** The parentId of a track, or null. */
json parentOf (const json& track)
{
    return track.contains ("parentId") ? track.at ("parentId") : json();
}

/** `parent`'s tracks (null: those in no group), each followed by what is in it. */
void appendTree (const Tracks& tracks, const json& parent, Tracks& result)
{
    for (const auto& track : tracks)
        if (parentOf (track) == parent)
        {
            result.push_back (track);
            appendTree (tracks, track.at ("id"), result);
        }
}

/** What track.move should do, computed on the tree: every place among the tracks of `parent` that `moved` can have, as
    its index -> the whole track list after the move. */
std::map<int, Tracks> placesIn (const Tracks& before, const json& moved, const json& parent)
{
    auto track = moved;
    track.erase ("parentId");
    if (!parent.is_null())
        track["parentId"] = parent;
    Tracks siblings;
    Tracks rest;
    for (const auto& other : before)
        if (other.at ("id") != moved.at ("id"))
            (parentOf (other) == parent ? siblings : rest).push_back (other);

    std::map<int, Tracks> places;
    for (std::size_t slot = 0; slot <= siblings.size(); ++slot)
    {
        auto order = siblings;
        order.insert (order.begin() + static_cast<std::ptrdiff_t> (slot), track);
        order.insert (order.end(), rest.begin(), rest.end());
        Tracks after;
        appendTree (order, json(), after);
        const auto at =
            std::find_if (after.begin(), after.end(), [&] (const json& t) { return t.at ("id") == moved.at ("id"); });
        places.emplace (static_cast<int> (at - after.begin()), after);
    }
    return places;
}
} // namespace

TEST_CASE ("T-123 AC1 track.move puts every track of nested groups exactly at the index in the given group, or refuses",
           "[tracks][groups]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    const auto x = f.createTrack ("audio", "x");
    const auto h1 = f.createTrack ("midi", "h1");
    const auto h2 = f.createTrack ("audio", "h2");
    const auto y = f.createTrack ("midi", "y");
    const auto z = f.createTrack ("audio", "Z");
    const auto inner = f.group ({h1, h2}, "H");
    f.group ({x, inner, y}, "G");
    REQUIRE (f.outline() == Outline{"A", "G", "G/x", "G/H", "H/h1", "H/h2", "G/y", "Z"});

    SECTION ("the nested group in the middle of its group") {}
    SECTION ("the nested group at the end of its group, a return and an empty group")
    {
        f.run ("track.move", {{"trackId", y}, {"index", 2}});
        f.createTrack ("return", "Room");
        f.group ({z}, "E");
        f.run ("track.delete", {{"trackId", z}});
        REQUIRE (f.outline() == Outline{"A", "G", "G/y", "G/x", "G/H", "H/h1", "H/h2", "E", "Room"});
    }
    SECTION ("the nested group at the start of its group, which ends the project")
    {
        f.run ("track.move", {{"trackId", x}, {"index", 6}});
        f.run ("track.delete", {{"trackId", z}});
        REQUIRE (f.outline() == Outline{"A", "G", "G/H", "H/h1", "H/h2", "G/y", "G/x"});
    }

    const auto before = f.run ("project.get");
    const auto tracks = before.at ("tracks").get<Tracks>();
    const auto count = static_cast<int> (tracks.size());
    int moved = 0;
    int refused = 0;
    for (const auto& track : tracks)
    {
        // Every group the track cannot go into: itself and the groups in it, all for a return.
        std::vector<json> targets{json()};
        for (const auto& other : tracks)
            if (other.at ("kind") == "group")
            {
                Tracks contents{track};
                appendTree (tracks, track.at ("id"), contents);
                if (track.at ("kind") == "return" || std::any_of (contents.begin(), contents.end(), [&] (const json& t)
                                                                  { return t.at ("id") == other.at ("id"); }))
                    checkRefused (f.dispatcher, "track.move",
                                  {{"trackId", track.at ("id")}, {"index", 0}, {"parentId", other.at ("id")}},
                                  "params.parentId");
                else
                    targets.push_back (other.at ("id"));
            }

        const auto check = [&] (const json& params, const std::map<int, Tracks>& places, int index)
        {
            INFO (track.at ("name") << ": " << params.dump());
            const auto place = places.find (index);
            if (place == places.end())
            {
                checkRefused (f.dispatcher, "track.move", params, "params.index");
                ++refused;
                return;
            }
            CHECK (f.run ("track.move", params).at ("tracks") == json (place->second));
            CHECK (f.run ("track.list").at ("tracks") == json (place->second));
            if (place->second != tracks)
                CHECK (f.run ("edit.undo").at ("description") == "track.move");
            REQUIRE (f.run ("project.get") == before); // one step; a move to where the track is adds none
            ++moved;
        };
        for (const auto& target : targets)
        {
            const auto places = placesIn (tracks, track, target);
            for (int index = 0; index < count; ++index)
            {
                check ({{"trackId", track.at ("id")}, {"index", index}, {"parentId", target}}, places, index);
                if (target == parentOf (track)) // the default
                    check ({{"trackId", track.at ("id")}, {"index", index}}, places, index);
            }
        }
    }
    CHECK (moved > 3 * count);
    CHECK (refused > 3 * count);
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

TEST_CASE ("T-122 commands for things a group does not have refuse it", "[tracks][groups][commands]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = f.sineTrack ("A", 440.0);
    const auto midi = f.createTrack ("midi", "M");
    const auto group = f.group ({a, midi});
    const auto clip = f.track (a).at ("clips").at (0).at ("id");

    checkRefused (d, "send.add", {{"trackId", a}, {"returnTrackId", group}}, "params.returnTrackId");
    checkRefused (d, "device.addInstrument", {{"trackId", group}}, "params.trackId");
    checkRefused (d, "track.setInput", {{"trackId", group}}, "params.trackId");
    checkRefused (d, "track.setMonitor", {{"trackId", group}, {"monitor", "in"}}, "params.trackId");
    checkRefused (d, "track.setArmed", {{"trackId", group}, {"armed", true}}, "params.trackId");
    checkRefused (d, "clip.createMidi", {{"trackId", group}, {"start", 0}, {"length", 4}}, "params.trackId");
    checkRefused (d, "clip.move", {{"clipId", clip}, {"trackId", group}, {"start", 0}}, "params.trackId");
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

TEST_CASE ("T-123 AC1 moving tracks and groups keeps their contents and running plugins, and changes the sound",
           "[tracks][groups][render][undo][project]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    const auto inner = f.group ({b}, "In");
    const auto outer = f.group ({c}, "Out");
    f.compressor (b);
    f.run ("automation.setPoints", {{"trackId", b}, {"target", "pan"}, {"points", {{{"beat", 0}, {"value", 0.5}}}}});
    f.run ("mixer.setVolume", {{"trackId", outer}, {"volumeDb", -100.0}});
    const auto before = f.run ("project.get");
    const auto sound = f.render();
    const auto object = [&f] (const std::string& id)
    { return vibe::model::findTrack (f.dispatcher.context().project()->edit(), id); };
    const std::vector<tracktion::Track*> objects{object (inner), object (b)};

    f.run ("track.setMute", {{"trackId", a}, {"muted", true}});
    const auto onlyB = f.render();
    f.run ("track.setMute", {{"trackId", a}, {"muted", false}});
    f.run ("track.setMute", {{"trackId", b}, {"muted", true}});
    const auto onlyA = f.render();
    f.run ("track.setMute", {{"trackId", b}, {"muted", false}});
    REQUIRE (peakOf (onlyB) > 0.01f);

    // The group with its track into the silent group: only A is left. The same objects, so nothing restarts.
    f.run ("track.move", {{"trackId", inner}, {"index", 3}, {"parentId", outer}});
    CHECK (f.outline() == Outline{"A", "Out", "Out/C", "Out/In", "In/B"});
    CHECK (objects == std::vector<tracktion::Track*>{object (inner), object (b)});
    CHECK (maxDifference (f.render(), onlyA) < 1.0e-6f);
    auto moved = f.track (b);
    CHECK (moved == before.at ("tracks").at (2)); // still in "In", with its clip, effect and automation
    const auto file = f.testEngine.tempDir().file ("Moved.vibe");
    const auto movedTracks = f.run ("track.list");
    f.run ("edit.undo");
    CHECK (f.run ("project.get").at ("tracks") == before.at ("tracks"));
    CHECK (maxDifference (f.render(), sound) < 1.0e-5f);
    f.run ("edit.redo");
    CHECK (f.run ("track.list") == movedTracks);
    CHECK (maxDifference (f.render(), onlyA) < 1.0e-6f);

    // Out of the groups again, one track only.
    f.run ("track.move", {{"trackId", b}, {"index", 0}, {"parentId", nullptr}});
    CHECK (f.outline() == Outline{"B", "A", "Out", "Out/C", "Out/In"});
    CHECK (maxDifference (f.render(), sound) < 1.0e-5f);

    const auto tracks = f.run ("track.list");
    f.run ("project.save", {{"path", pathOf (file)}});
    f.run ("project.new");
    f.run ("project.open", {{"path", pathOf (file)}});
    CHECK (f.run ("track.list") == tracks);
    CHECK (maxDifference (f.render(), sound) < 1.0e-5f);
}

TEST_CASE ("T-123 AC1 track.move validates parentId", "[tracks][groups][commands]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    const auto b = f.createTrack ("midi", "B");
    f.group ({b}, "Bus");
    checkRefused (f.dispatcher, "track.move", {{"trackId", a}, {"index", 0}, {"parentId", b}}, "params.parentId");
    checkRefused (f.dispatcher, "track.move", {{"trackId", a}, {"index", 0}, {"parentId", "master"}},
                  "params.parentId");
    checkRefused (f.dispatcher, "track.move", {{"trackId", b}, {"index", 3}, {"parentId", nullptr}}, "params.index");
    const auto unknown = f.dispatcher.dispatch ("track.move", {{"trackId", a}, {"index", 0}, {"parentId", "nope"}});
    REQUIRE_FALSE (unknown.ok());
    CHECK (unknown.error().code == ErrorCode::trackNotFound);

    // The message helps to correct the call: the allowed range, and that parentId is missing.
    const auto result = f.dispatcher.dispatch ("track.move", {{"trackId", b}, {"index", 0}});
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().message == "params.index: must be from 2 to 2 to be directly in group \"Bus\" (got 0); "
                                     "without parentId the track stays in the group it is in (or in none)");
}

TEST_CASE ("T-123 AC1 the error for an index inside a nested group names the allowed range",
           "[tracks][groups][commands]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    const auto x = f.createTrack ("midi", "x");
    const auto h1 = f.createTrack ("midi", "h1");
    const auto h2 = f.createTrack ("midi", "h2");
    const auto y = f.createTrack ("midi", "y");
    const auto deep = f.group ({h2}, "Deep");
    const auto inner = f.group ({h1, deep}, "H");
    const auto outer = f.group ({x, inner, y}, "G");
    REQUIRE (f.outline() == Outline{"A", "G", "G/x", "G/H", "H/h1", "H/Deep", "Deep/h2", "G/y"});
    const auto messageAt = [&f] (const std::string& id, int index, const json& parent)
    {
        const auto result =
            f.dispatcher.dispatch ("track.move", {{"trackId", id}, {"index", index}, {"parentId", parent}});
        REQUIRE_FALSE (result.ok());
        return result.error().message;
    };

    // Positions without x: A 0, G 1, H 2, h1 3, Deep 4, h2 5, y 6.
    for (const int index : {3, 4, 5})
        CHECK (messageAt (x, index, outer) ==
               "params.index: must be from 2 to 7, but not from 3 to 5 (inside group \"H\"), to be directly in "
               "group \"G\" (got " +
                   std::to_string (index) + ")");
    // Positions without A: G 0, x 1, H 2, h1 3, Deep 4, h2 5, y 6.
    CHECK (messageAt (a, 5, nullptr) == "params.index: must be from 0 to 7, but not from 1 to 6 (inside group \"G\"), "
                                        "to be in no group (got 5)");
    for (const int index : {2, 6, 7}) // the edges of the range are places
        CHECK (f.dispatcher.dispatch ("track.move", {{"trackId", x}, {"index", index}, {"parentId", outer}}).ok());
}

TEST_CASE ("T-123 track.delete deletes a group with everything in it, in one undo step",
           "[tracks][groups][undo][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    const auto room = f.createTrack ("return", "Room");
    const auto inner = f.group ({b}, "In");
    const auto outer = f.group ({a, inner}, "Out");
    f.compressor (outer);
    f.compressor (b);
    for (const auto& id : {outer, b, c})
        f.run ("send.add", {{"trackId", id}, {"returnTrackId", room}, {"levelDb", -6.0}});
    f.run ("automation.setPoints",
           {{"trackId", outer}, {"target", "send:" + room}, {"points", {{{"beat", 0}, {"value", -3}}}}});
    f.run ("track.setMute", {{"trackId", outer}, {"muted", true}});
    const auto withoutGroup = f.render();
    f.run ("track.setMute", {{"trackId", outer}, {"muted", false}});
    const auto before = f.run ("project.get");
    const auto sound = f.render();
    REQUIRE (maxDifference (sound, withoutGroup) > 0.05f);

    CHECK (f.run ("track.delete", {{"trackId", outer}}) == json{{"deletedTrackId", outer}});
    CHECK (f.outline() == Outline{"C", "Room"});
    CHECK (maxDifference (f.render(), withoutGroup) < 1.0e-6f);
    CHECK (f.run ("edit.undo").at ("description") == "track.delete");
    CHECK (f.run ("project.get") == before);
    CHECK (maxDifference (f.render(), sound) < 1.0e-5f);
    f.run ("edit.redo");
    CHECK (f.outline() == Outline{"C", "Room"});
    f.run ("edit.undo");

    // A soloed track deleted with its group no longer silences the others.
    f.run ("track.setSolo", {{"trackId", b}, {"soloed", true}});
    REQUIRE (f.dispatcher.dispatch ("track.delete", {{"trackId", outer}}).ok());
    CHECK (maxDifference (f.render(), withoutGroup) < 1.0e-6f);
    f.run ("edit.undo");
    f.run ("edit.undo");

    // Deleting the return removes the group's send with those of the tracks.
    f.run ("track.delete", {{"trackId", room}});
    CHECK (f.track (outer).at ("sends") == json::array());
    CHECK (f.track (b).at ("sends") == json::array());
    f.run ("edit.undo");
    CHECK (f.run ("project.get") == before);
}

TEST_CASE ("T-123 AC2 analysing and exporting a group renders its processed sum", "[tracks][groups][analysis][export]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto c = f.sineTrack ("C", 880.0);
    const auto room = f.createTrack ("return", "Room");
    const auto inner = f.group ({a, b}, "In");
    f.compressor (inner);
    f.run ("mixer.setVolume", {{"trackId", inner}, {"volumeDb", -4.0}});
    f.run ("mixer.setPan", {{"trackId", inner}, {"pan", -0.5}});

    const auto analyse = [&f] (const std::vector<std::string>& ids)
    {
        auto result = vibe::analysis::renderForAnalysis (*f.dispatcher.context().project(),
                                                         vibe::analysis::AnalysisTarget::tracks (ids), 0.0, 0.5);
        INFO (result.message);
        REQUIRE (result.ok());
        return std::move (result.audio);
    };
    const auto levels = [&f] (const json& target)
    {
        auto params = target;
        params["start"] = 0;
        params["end"] = 1;
        return f.run ("analysis.analyze", params).at ("levels");
    };
    const auto mute = [&f] (const std::string& id, bool muted)
    { f.run ("track.setMute", {{"trackId", id}, {"muted", muted}}); };

    // The group alone in the mix, on a master at 0 dB: what the group's sum is.
    f.run ("mixer.setVolume", {{"trackId", "master"}, {"volumeDb", 0.0}});
    mute (c, true);
    const auto expected = f.render();
    const auto expectedLevels = levels (json::object());
    mute (b, true);
    const auto expectedWithoutB = f.render();
    mute (b, false);
    mute (c, false);
    REQUIRE (peakOf (expected) > 0.05f);
    REQUIRE (maxDifference (expected, expectedWithoutB) > 0.05f);

    // Not in the group's sum: its sends, the group around it, the master, mute and solo.
    const auto outer = f.group ({inner}, "Out");
    f.compressor (outer);
    f.run ("mixer.setVolume", {{"trackId", outer}, {"volumeDb", -20.0}});
    f.run ("mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -10.0}});
    f.run ("send.add", {{"trackId", inner}, {"returnTrackId", room}});
    f.run ("send.add", {{"trackId", a}, {"returnTrackId", room}});
    f.run ("track.setSolo", {{"trackId", a}, {"soloed", true}});
    mute (inner, true);
    mute (outer, true);
    const auto project = f.run ("project.get");

    CHECK (maxDifference (analyse ({inner}), expected) < 1.0e-5f);
    const auto groupLevels = levels ({{"target", "tracks"}, {"trackIds", {inner}}});
    for (const auto* key : {"integratedLufs", "samplePeakDb", "truePeakDb", "crestFactorDb"})
    {
        INFO (key);
        CHECK (groupLevels.at (key).get<double>() ==
               Catch::Approx (expectedLevels.at (key).get<double>()).margin (0.01));
    }
    // A track in it, or the group in a listed group, is not added twice.
    CHECK (maxDifference (analyse ({b, inner}), expected) < 1.0e-5f);
    CHECK (maxDifference (analyse ({outer, inner}), analyse ({outer})) < 1.0e-6f);
    CHECK (peakOf (analyse ({outer})) < 0.5f * peakOf (expected));
    // With a track outside: the sum of both.
    auto sum = analyse ({c});
    for (int ch = 0; ch < 2; ++ch)
        sum.addFrom (ch, 0, expected, ch, 0, sum.getNumSamples());
    CHECK (maxDifference (analyse ({c, inner}), sum) < 1.0e-5f);

    // export.audio of the group is the same audio.
    const auto file = f.testEngine.tempDir().file ("Group.wav");
    const auto exportParams = [&] (const json& ids)
    {
        return json{{"path", pathOf (file)}, {"format", "wav"}, {"bitDepth", "32f"}, {"start", 0}, {"end", 0.5},
                    {"trackIds", ids}};
    };
    f.run ("export.audio", exportParams ({inner}));
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    {
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> exported (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&exported, 0, exported.getNumSamples(), 0, true, true));
        CHECK (maxDifference (exported, expected) < 1.0e-5f);
    }
    REQUIRE (file.deleteFile());
    checkRefused (f.dispatcher, "export.audio", exportParams (json::array()), "params.trackIds");
    checkRefused (f.dispatcher, "export.audio", exportParams ({inner, "nope"}), "params.trackIds[1]");
    CHECK_FALSE (file.existsAsFile());
    CHECK (f.run ("project.get") == project);

    // A muted track inside the group is not in its sum.
    mute (b, true);
    CHECK (maxDifference (analyse ({inner}), expectedWithoutB) < 1.0e-5f);
}

namespace
{
/** Calls `wait` until `done` returns true; false after 10 s. For levels: a meter's peak hold falls with the audio that
    was processed, not with the wall clock, and a loaded machine processes less than real time. */
template <typename Done, typename Wait>
bool waitUntil (Done&& done, Wait&& wait)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while (!done())
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        wait();
    }
    return true;
}

/** The loudest reading of a meter while the audio device plays for `milliseconds`, without a message loop. */
template <typename Read>
double loudestWithoutMessages (int milliseconds, Read&& read)
{
    double loudest = vibe::audio::meterFloorDb;
    for (int waited = 0; waited < milliseconds; waited += 20)
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (20));
        loudest = std::max (loudest, static_cast<double> (read()));
    }
    return loudest;
}
} // namespace

TEST_CASE ("T-123 AC2 mixer.getMeters reports a group's level after its effects, volume and mute",
           "[tracks][groups][meters][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto a = f.sineTrack ("A", 440.0, 20.0);
    const auto b = f.sineTrack ("B", 440.0, 20.0);
    const auto group = f.group ({a, b}, "Bus");
    /** The highest level that may be read now: what the track plays, or played before the last change. */
    constexpr double tolerance = 0.3;
    std::map<std::string, double> ceiling{{a, -12.04}, {b, -12.04}, {group, -6.02}};
    /** Reads all meters: no reading may be above its ceiling, at any time (a burst when the files open). */
    const auto peak = [&] (const std::string& id)
    {
        double result = 0.0;
        const auto readings = f.run ("mixer.getMeters").at ("tracks");
        for (const auto& meter : readings)
        {
            const auto trackId = meter.at ("trackId").get<std::string>();
            const auto level = meter.at ("peakDb").get<double>();
            INFO ("track " << trackId);
            CHECK (level <= ceiling.at (trackId) + tolerance);
            if (trackId == id)
                result = level;
        }
        return result;
    };
    const auto loudest = [&] (const std::string& id)
    {
        double result = vibe::audio::meterFloorDb;
        for (int i = 0; i < 15; ++i)
        {
            pumpMessageLoop (20);
            result = std::max (result, peak (id));
        }
        return result;
    };
    const auto meters = f.run ("mixer.getMeters").at ("tracks"); // in project.get order
    REQUIRE (meters.size() == 3);
    CHECK (meters.at (0).at ("trackId") == group);
    CHECK (meters.at (1).at ("trackId") == a);
    CHECK (peak (group) < -100.0);

    /** Waits until the loudest reading of a track is `expected`, which is then its ceiling. */
    const auto settlesAt = [&] (const std::string& id, double expected)
    {
        double level = 0.0;
        const auto settled = waitUntil (
            [&]
            {
                level = loudest (id);
                return std::abs (level - expected) <= tolerance;
            },
            [] {});
        INFO ("level " << level << ", expected " << expected);
        CHECK (settled);
        ceiling[id] = expected;
    };

    vibe::test::fillScratchBuffersWithNoise();
    f.run ("transport.play");
    // Two equal sines: each track peaks at -12 dBFS, their sum at -6 dBFS.
    settlesAt (a, -12.04);
    settlesAt (group, -6.02);
    f.run ("mixer.setVolume", {{"trackId", group}, {"volumeDb", -20.0}});
    settlesAt (group, -26.02);
    settlesAt (a, -12.04);
    f.run ("track.setMute", {{"trackId", group}, {"muted", true}});
    const auto silent = waitUntil ([&] { return loudest (group) < -100.0; }, [] {});
    CHECK (silent);
    f.run ("transport.stop");
}

TEST_CASE ("T-123 live playback follows mute and solo at once when tracks change groups or are deleted",
           "[tracks][groups][realtime]")
{
    // T-122: Tracktion re-evaluates what mute and solo silence from the message loop; the engine does it in the
    // command (Project::settlePendingChanges). No message loop runs here between the command and the measurement.
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto a = f.sineTrack ("A", 440.0, 30.0);
    const auto b = f.sineTrack ("B", 660.0, 30.0);
    const auto group = f.group ({a}, "Bus");
    f.run ("track.setMute", {{"trackId", b}, {"muted", true}});
    f.run ("track.setMute", {{"trackId", group}, {"muted", true}});
    const auto* master = vibe::masterOutputMeter (f.testEngine.engine());
    REQUIRE (master != nullptr);
    /** The louder channel. Never above one sine: only one of the tracks is audible at a time. */
    double loudestEver = vibe::audio::meterFloorDb;
    const auto masterPeak = [master, &loudestEver]
    {
        const auto reading = master->read();
        const auto level = vibe::audio::levelToMeterDb (std::max (reading.peak[0], reading.peak[1]));
        loudestEver = std::max (loudestEver, static_cast<double> (level));
        return level;
    };
    /** Runs one command and nothing else on the message thread. */
    const auto dispatchOnly = [&f] (std::string_view method, const json& params = json::object())
    {
        const auto result = f.dispatcher.dispatch (method, params);
        INFO (result.toJson().dump());
        REQUIRE (result.ok());
    };
    const auto sleep = [] { std::this_thread::sleep_for (std::chrono::milliseconds (20)); };
    const auto isAudible = [&] { return waitUntil ([&] { return masterPeak() > -30.0; }, sleep); };
    const auto becomesSilent = [&]
    {
        // A whole window: a single reading is also silent while the audio thread is held up (LevelMeter).
        return waitUntil ([&] { return loudestWithoutMessages (400, masterPeak) < -40.0; }, [] {});
    };

    // First with A audible while the files open (muted, nothing could be heard of what plays then): no burst.
    f.run ("track.setMute", {{"trackId", group}, {"muted", false}});
    vibe::test::fillScratchBuffersWithNoise();
    f.run ("transport.play");
    CHECK (isAudible());
    CHECK (loudestWithoutMessages (200, masterPeak) <= -12.04 + 0.3);
    f.run ("transport.stop");
    f.run ("track.setMute", {{"trackId", group}, {"muted", true}});
    f.run ("transport.setPosition", {{"position", 0}});
    // Silent all along a whole window, so that nothing of this is left in the meter.
    CHECK (waitUntil ([&] { return loudestWithoutMessages (400, masterPeak) < -100.0; }, [] {}));

    f.run ("transport.play");
    // Everything is muted: silent from the start.
    double loudestAtStart = vibe::audio::meterFloorDb;
    const auto started = waitUntil ([&] { return f.run ("transport.get").at ("position").get<double>() > 1.0; },
                                    [&]
                                    {
                                        pumpMessageLoop (20);
                                        loudestAtStart = std::max (loudestAtStart, static_cast<double> (masterPeak()));
                                    });
    REQUIRE (started);
    CHECK (loudestAtStart < -100.0);

    dispatchOnly ("track.move", {{"trackId", a}, {"index", 0}, {"parentId", nullptr}}); // out of the muted group
    CHECK (isAudible());
    dispatchOnly ("edit.undo");
    CHECK (becomesSilent());
    dispatchOnly ("track.ungroup", {{"trackId", group}});
    CHECK (isAudible());
    dispatchOnly ("edit.undo");
    CHECK (becomesSilent());

    // Deleting the only soloed track makes the others audible.
    f.run ("track.setMute", {{"trackId", b}, {"muted", false}});
    f.run ("track.setSolo", {{"trackId", a}, {"soloed", true}});
    CHECK (becomesSilent());
    dispatchOnly ("track.delete", {{"trackId", group}});
    CHECK (isAudible());
    f.run ("transport.stop");
    CHECK (loudestEver <= -12.04 + 0.3);
}

TEST_CASE ("T-123 AC3 volume automation of a group is audible in the render", "[tracks][groups][automation][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto group = f.group ({a, b}, "Bus");
    const auto dry = f.render();
    // Silent for the first quarter beat (0.125 s), then at 0 dB.
    f.run ("automation.setPoints",
           {{"trackId", group},
            {"target", "volume"},
            {"points",
             {{{"beat", 0}, {"value", -100}}, {{"beat", 0.25}, {"value", -100}}, {{"beat", 0.25}, {"value", 0}}}}});
    const auto automated = f.render();
    constexpr int step = 6000; // samples
    constexpr int margin = 600;
    CHECK (automated.getMagnitude (0, step - margin) < 1.0e-4f);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = step + margin; i < automated.getNumSamples(); i += 7)
            REQUIRE (std::abs (automated.getSample (ch, i) - dry.getSample (ch, i)) < 1.0e-4f);
    f.run ("edit.undo");
    CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
}

TEST_CASE ("T-123 AC3 a send from a group sends its processed sum to the return", "[tracks][groups][sends][render]")
{
    Fixture f;
    const auto a = f.sineTrack ("A", 440.0);
    const auto b = f.sineTrack ("B", 660.0);
    const auto room = f.createTrack ("return", "Room");
    const auto inner = f.group ({a, b}, "In");
    f.compressor (inner);
    f.run ("mixer.setVolume", {{"trackId", inner}, {"volumeDb", -6.0}});
    const auto processed = f.render(); // through the group
    const auto before = f.run ("project.get");
    const auto times = [] (juce::AudioBuffer<float> buffer, float gain)
    {
        buffer.applyGain (gain);
        return buffer;
    };
    const auto gainOf = [] (double dB) { return static_cast<float> (std::pow (10.0, dB / 20.0)); };

    // Post-fader at -6 dB: the return adds half of what the group plays.
    const auto added = f.run ("send.add", {{"trackId", inner}, {"returnTrackId", room}, {"levelDb", -6.0}});
    const json send{{"returnTrackId", room}, {"levelDb", -6.0}, {"preFader", false}};
    CHECK (added.at ("track").at ("sends") == json::array ({send}));
    CHECK (f.track (inner).at ("sends") == json::array ({send}));
    CHECK (maxDifference (f.render(), times (processed, 1.0f + gainOf (-6.0))) < 1.0e-5f);

    SECTION ("in a nested group, level, undo and save")
    {
        const auto outer = f.group ({inner}, "Out");
        f.run ("mixer.setVolume", {{"trackId", outer}, {"volumeDb", -100.0}}); // the send does not go through it
        CHECK (maxDifference (f.render(), times (processed, gainOf (-6.0))) < 1.0e-5f);
        f.run ("send.setLevel", {{"trackId", inner}, {"returnTrackId", room}, {"levelDb", 0.0}});
        CHECK (maxDifference (f.render(), processed) < 1.0e-5f);
        f.run ("edit.undo");
        CHECK (maxDifference (f.render(), times (processed, gainOf (-6.0))) < 1.0e-5f);
        const auto tracks = f.run ("track.list");
        const auto file = f.testEngine.tempDir().file ("Sends.vibe");
        f.run ("project.save", {{"path", pathOf (file)}});
        f.run ("project.open", {{"path", pathOf (file)}});
        CHECK (f.run ("track.list") == tracks);
        CHECK (maxDifference (f.render(), times (processed, gainOf (-6.0))) < 1.0e-5f);
    }

    SECTION ("pre-fader, mute and solo")
    {
        f.run ("send.remove", {{"trackId", inner}, {"returnTrackId", room}});
        CHECK (f.run ("project.get") == before);
        f.run ("send.add", {{"trackId", inner}, {"returnTrackId", room}, {"preFader", true}});
        f.run ("mixer.setVolume", {{"trackId", inner}, {"volumeDb", -100.0}});
        CHECK (maxDifference (f.render(), times (processed, gainOf (6.0))) < 1.0e-5f);
        // An effect added later still comes before the send.
        const auto eq = f.run ("device.addEffect", {{"trackId", inner}, {"pluginId", "eq"}}).at ("device").at ("id");
        f.run ("device.setParameter", {{"deviceId", eq}, {"parameterId", "lowShelfGain"}, {"value", -20.0}});
        CHECK (maxDifference (f.render(), times (processed, gainOf (6.0))) > 0.01f);
        f.run ("device.remove", {{"deviceId", eq}});

        f.run ("track.setSolo", {{"trackId", a}, {"soloed", true}}); // only A goes through the group into the send
        f.run ("track.setMute", {{"trackId", b}, {"muted", true}});
        const auto onlyA = f.render();
        CHECK (peakOf (onlyA) > 0.05f);
        f.run ("track.setMute", {{"trackId", b}, {"muted", false}});
        CHECK (maxDifference (f.render(), onlyA) < 1.0e-6f);
        f.run ("track.setSolo", {{"trackId", a}, {"soloed", false}});
        f.run ("track.setMute", {{"trackId", inner}, {"muted", true}});
        CHECK (peakOf (f.render()) < 1.0e-6f);
    }

    SECTION ("the send level can be automated")
    {
        const auto targets = f.run ("automation.listTargets", {{"trackId", inner}}).at ("targets");
        CHECK (std::any_of (targets.begin(), targets.end(),
                            [&] (const json& t) { return t.at ("target") == "send:" + room; }));
        f.run ("automation.setPoints",
               {{"trackId", inner}, {"target", "send:" + room}, {"points", {{{"beat", 0}, {"value", 0}}}}});
        CHECK (maxDifference (f.render(), times (processed, 2.0f)) < 1.0e-4f);
    }

    SECTION ("no feedback: returns stay out of groups and do not send, and a group has one send per return")
    {
        checkRefused (f.dispatcher, "track.move", {{"trackId", room}, {"index", 1}, {"parentId", inner}},
                      "params.parentId");
        checkRefused (f.dispatcher, "track.group", {{"trackIds", {room}}}, "params.trackIds[0]");
        checkRefused (f.dispatcher, "track.create", {{"kind", "return"}, {"index", 1}}, "params.index");
        checkRefused (f.dispatcher, "send.add", {{"trackId", room}, {"returnTrackId", room}}, "params.trackId");
        checkRefused (f.dispatcher, "send.add", {{"trackId", inner}, {"returnTrackId", room}}, "params.returnTrackId");
        checkRefused (f.dispatcher, "send.add", {{"trackId", inner}, {"returnTrackId", inner}}, "params.returnTrackId");
    }
}

TEST_CASE ("T-123 AC4 version.diff describes added, removed, moved and regrouped groups", "[tracks][groups][versions]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    const auto b = f.createTrack ("midi", "B");
    const auto c = f.createTrack ("midi", "C");
    f.createTrack ("return", "Room");
    f.run ("project.save", {{"path", pathOf (f.testEngine.tempDir().file ("Diff.vibe"))}});
    const auto save = [&f] (const std::string& name)
    { return f.run ("version.save", {{"name", name}}).at ("version").at ("id").get<std::string>(); };
    struct Diff
    {
        std::vector<std::string> kinds;
        std::vector<std::string> descriptions;
        json changes;
        std::string summary;
    };
    const auto diff = [&f] (const std::string& from, const std::string& to)
    {
        const auto result = f.run ("version.diff", {{"from", from}, {"to", to}});
        Diff lines;
        lines.changes = result.at ("changes");
        for (const auto& change : lines.changes)
        {
            lines.kinds.push_back (change.at ("kind").get<std::string>());
            lines.descriptions.push_back (change.at ("description").get<std::string>());
        }
        lines.summary = result.at ("summary").get<std::string>();
        return lines;
    };
    using Lines = std::vector<std::string>;

    const auto flat = save ("flat");
    const auto synths = f.group ({a, b}, "Synths");
    f.compressor (synths);
    auto result = diff (flat, "current");
    CHECK (result.descriptions == Lines{"Track \"Synths\" (group) added with 1 device",
                                        "Track \"A\" moved into group \"Synths\"",
                                        "Track \"B\" moved into group \"Synths\""});
    CHECK (result.kinds == Lines{"trackAdded", "trackRegrouped", "trackRegrouped"});
    CHECK (result.summary == "1 track added, 2 tracks regrouped.");
    CHECK (result.changes.at (1).at ("trackId") == a);
    CHECK (result.changes.at (1).at ("toText") == synths);
    CHECK_FALSE (result.changes.at (1).contains ("fromText"));
    CHECK (result.changes.at (1).at ("from") == 0.0);
    CHECK (result.changes.at (1).at ("to") == 1.0);

    const auto grouped = save ("grouped");
    CHECK (diff (grouped, "current").kinds.empty());
    CHECK (diff (grouped, flat).descriptions == Lines{"Track \"Synths\" (group) removed (it had 1 device)",
                                                      "Track \"A\" moved out of group \"Synths\"",
                                                      "Track \"B\" moved out of group \"Synths\""});

    // A nested group is regrouped like a track; its own tracks come along without a change of their own.
    const auto bus = f.group ({c}, "Bus");
    f.run ("track.move", {{"trackId", synths}, {"index", 1}, {"parentId", bus}});
    REQUIRE (f.outline() == Outline{"Bus", "Bus/Synths", "Synths/A", "Synths/B", "Bus/C", "Room"});
    CHECK (diff (grouped, "current").descriptions == Lines{"Track \"Bus\" (group) added",
                                                           "Track \"Synths\" moved into group \"Bus\"",
                                                           "Track \"C\" moved into group \"Bus\""});
    const auto nested = save ("nested");
    f.run ("track.move", {{"trackId", a}, {"index", 4}, {"parentId", bus}});
    result = diff (nested, "current");
    CHECK (result.descriptions == Lines{"Track \"A\" moved from group \"Synths\" to group \"Bus\""});
    CHECK (result.changes.at (0).at ("fromText") == synths);
    CHECK (result.changes.at (0).at ("toText") == bus);
    f.run ("edit.undo");

    // Moving a group past a track is one change; so is a group's order inside its group.
    f.run ("track.move", {{"trackId", bus}, {"index", 1}, {"parentId", nullptr}});
    CHECK (diff (nested, "current").kinds == Lines{"trackMoved"});
    f.run ("edit.undo");
    f.run ("track.move", {{"trackId", synths}, {"index", 2}});
    result = diff (nested, "current");
    CHECK (result.descriptions == Lines{"Track \"C\" moved from index 4 to index 1"});
    f.run ("edit.undo");

    // Deleting a group with its tracks; a track added in a group.
    f.run ("track.delete", {{"trackId", synths}});
    f.run ("track.create", {{"kind", "audio"}, {"name", "New"}, {"index", 1}});
    CHECK (diff (nested, "current").descriptions ==
           Lines{"Track \"Synths\" (group) removed from group \"Bus\" (it had 1 device)",
                 "Track \"A\" (MIDI) removed from group \"Synths\"", "Track \"B\" (MIDI) removed from group \"Synths\"",
                 "Track \"New\" (audio) added to group \"Bus\""});
}
