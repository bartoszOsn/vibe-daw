// T-081: version.diff (differences between two project states).

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/versioning/VersionDiff.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

ErrorCode failingCode (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    return result.error().code;
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

json diff (CommandDispatcher& dispatcher, const std::string& from, const std::string& to, const json& extra = {})
{
    json params{{"from", from}, {"to", to}};
    if (extra.is_object())
        params.update (extra);
    const auto result = call (dispatcher, "version.diff", params);
    INFO (result.dump (2));
    CHECK (result.at ("from") == from);
    CHECK (result.at ("to") == to);
    CHECK (result.at ("changeCount").get<std::size_t>() >= result.at ("changes").size());
    return result;
}

/** The changes of a diff result as "kind" or "kind:property" strings. */
std::multiset<std::string> kinds (const json& result)
{
    std::multiset<std::string> out;
    for (const auto& change : result.at ("changes"))
    {
        auto kind = change.at ("kind").get<std::string>();
        if (change.contains ("property"))
            kind += ":" + change.at ("property").get<std::string>();
        out.insert (kind);
    }
    return out;
}

const json& changeOfKind (const json& result, const std::string& kind)
{
    for (const auto& change : result.at ("changes"))
        if (change.at ("kind") == kind)
            return change;
    FAIL ("no change of kind " << kind << " in " << result.dump (2));
    static const json none;
    return none;
}

/** The AC1 fixture: a saved project with tracks Lead (synth, clip with 3 notes) and Bass (clip), saved as v1. */
struct Fixture
{
    explicit Fixture (CommandDispatcher& d)
        : dispatcher (d)
    {
        call (dispatcher, "project.new");
        lead = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}}).at ("track").at ("id");
        bass = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Bass"}}).at ("track").at ("id");
        synth = call (dispatcher, "device.addInstrument", {{"trackId", lead}}).at ("device").at ("id");
        leadClip = call (dispatcher, "clip.createMidi", {{"trackId", lead}, {"start", 0}, {"length", 4}})
                       .at ("clip")
                       .at ("id");
        call (dispatcher, "notes.add",
              {{"clipId", leadClip},
               {"notes", json::array ({{{"pitch", 60}, {"start", 0}, {"length", 1}},
                                       {{"pitch", 64}, {"start", 1}, {"length", 1}},
                                       {{"pitch", 67}, {"start", 2}, {"length", 1}}})}});
        bassClip = call (dispatcher, "clip.createMidi", {{"trackId", bass}, {"start", 0}, {"length", 4}})
                       .at ("clip")
                       .at ("id");
        call (dispatcher, "project.save", {{"path", pathOf (dir.file ("Diff.vibe"))}});
        call (dispatcher, "version.save", {{"name", "base"}});
    }

    CommandDispatcher& dispatcher;
    vibe::test::TempDir dir;
    json lead;
    json bass;
    json synth;
    json leadClip;
    json bassClip;
};
} // namespace

TEST_CASE ("T-081 AC1 one track added, tempo 120 to 100, a clip moved and a volume change: exactly these are listed",
           "[versions][diff]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    Fixture fixture (dispatcher);

    const auto pads = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Pads"}}).at ("track").at ("id");
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 100.0}});
    call (dispatcher, "clip.move", {{"clipId", fixture.bassClip}, {"start", 8}});
    call (dispatcher, "mixer.setVolume", {{"trackId", fixture.lead}, {"volumeDb", -6.0}});
    call (dispatcher, "version.save", {{"name", "changed"}});

    const auto checkForward = [&] (const json& result)
    {
        CHECK (kinds (result) == std::multiset<std::string>{"tempo", "trackAdded", "clipMoved", "mixer:volumeDb"});
        CHECK (result.at ("changeCount") == 4);
        CHECK (result.at ("truncated") == false);
        CHECK (result.at ("summary") == "Tempo 120 to 100 BPM, 1 track added, 1 volume change, 1 clip moved.");

        const auto& tempo = changeOfKind (result, "tempo");
        CHECK (tempo.at ("from") == 120.0);
        CHECK (tempo.at ("to") == 100.0);

        const auto& added = changeOfKind (result, "trackAdded");
        CHECK (added.at ("trackId") == pads);
        CHECK (added.at ("trackName") == "Pads");

        const auto& moved = changeOfKind (result, "clipMoved");
        CHECK (moved.at ("clipId") == fixture.bassClip);
        CHECK (moved.at ("trackId") == fixture.bass);
        CHECK (moved.at ("from") == 0.0);
        CHECK (moved.at ("to") == 8.0);
        CHECK_FALSE (moved.contains ("fromText")); // same track

        const auto& volume = changeOfKind (result, "mixer");
        CHECK (volume.at ("trackId") == fixture.lead);
        CHECK (volume.at ("from") == 0.0);
        CHECK (volume.at ("to") == -6.0);
        CHECK (volume.at ("description") == "Track \"Lead\" volume changed from 0 to -6 dB");
    };

    SECTION ("between two saved versions")
    {
        const auto result = diff (dispatcher, "v1", "v2");
        checkForward (result);
        // Stable order: tempo first, then tracks in arrangement order (Lead, Bass, Pads).
        REQUIRE (result.at ("changes").size() == 4);
        CHECK (result.at ("changes")[0].at ("kind") == "tempo");
        CHECK (result.at ("changes")[1].at ("kind") == "mixer");
        CHECK (result.at ("changes")[2].at ("kind") == "clipMoved");
        CHECK (result.at ("changes")[3].at ("kind") == "trackAdded");
    }

    SECTION ("from a version to the current state")
    {
        checkForward (diff (dispatcher, "v1", "current"));
    }

    SECTION ("the reverse diff lists the reverse changes")
    {
        const auto result = diff (dispatcher, "v2", "v1");
        CHECK (kinds (result) == std::multiset<std::string>{"tempo", "trackRemoved", "clipMoved", "mixer:volumeDb"});
        CHECK (result.at ("summary") == "Tempo 100 to 120 BPM, 1 track removed, 1 volume change, 1 clip moved.");
        CHECK (changeOfKind (result, "trackRemoved").at ("trackId") == pads);
    }

    SECTION ("the diff changes nothing: project state and undo history are kept")
    {
        const auto before = call (dispatcher, "project.get");
        const auto history = call (dispatcher, "edit.getHistory");
        diff (dispatcher, "v1", "v2");
        CHECK (call (dispatcher, "project.get") == before);
        CHECK (call (dispatcher, "edit.getHistory") == history);
        CHECK (call (dispatcher, "version.list").at ("versions").size() == 2);
    }
}

TEST_CASE ("T-081 AC2 a version compared with itself has no changes and the summary \"No changes\"", "[versions][diff]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    Fixture fixture (dispatcher);
    // Some state that must survive a save/load round trip unchanged.
    call (dispatcher, "device.setParameter", {{"deviceId", fixture.synth}, {"parameterId", "level"}, {"value", -9.0}});
    call (dispatcher, "automation.setPoints",
          {{"trackId", fixture.lead},
           {"target", "volume"},
           {"points", json::array ({{{"beat", 0}, {"value", -12.0}}, {{"beat", 4}, {"value", 0.0}}})}});
    call (dispatcher, "version.save", {{"name", "with automation"}});

    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
             {"v1", "v1"}, {"v2", "v2"}, {"current", "current"}, {"v2", "current"}, {"current", "v2"}})
    {
        INFO (from << " -> " << to);
        const auto result = diff (dispatcher, from, to);
        CHECK (result.at ("changes") == json::array());
        CHECK (result.at ("changeCount") == 0);
        CHECK (result.at ("truncated") == false);
        CHECK (result.at ("summary") == "No changes");
    }
}

TEST_CASE ("T-081 version.diff reports tracks, clips, notes, devices, parameters, mixer, sends and automation",
           "[versions][diff]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    Fixture fixture (dispatcher);

    const auto reverb =
        call (dispatcher, "track.create", {{"kind", "return"}, {"name", "Reverb"}}).at ("track").at ("id");
    call (dispatcher, "version.save", {{"name", "with return"}}); // v2

    call (dispatcher, "track.rename", {{"trackId", fixture.bass}, {"name", "Sub"}});
    call (dispatcher, "track.move", {{"trackId", fixture.bass}, {"index", 0}});
    call (dispatcher, "track.setMute", {{"trackId", fixture.lead}, {"muted", true}});
    call (dispatcher, "track.setSolo", {{"trackId", fixture.bass}, {"soloed", true}});
    call (dispatcher, "mixer.setPan", {{"trackId", fixture.lead}, {"pan", 0.5}});
    call (dispatcher, "send.add", {{"trackId", fixture.lead}, {"returnTrackId", reverb}, {"levelDb", -12.0}});
    call (dispatcher, "notes.add",
          {{"clipId", fixture.leadClip}, {"notes", json::array ({{{"pitch", 72}, {"start", 3}, {"length", 1}}})}});
    call (dispatcher, "clip.update", {{"clipId", fixture.leadClip}, {"name", "Hook"}, {"muted", true}});
    call (dispatcher, "clip.move", {{"clipId", fixture.bassClip}, {"trackId", fixture.lead}, {"start", 4}});
    const auto newClip = call (dispatcher, "clip.createMidi", {{"trackId", fixture.bass}, {"start", 8}, {"length", 2}})
                             .at ("clip")
                             .at ("id");
    call (dispatcher, "device.setParameter", {{"deviceId", fixture.synth}, {"parameterId", "level"}, {"value", -12.0}});
    call (dispatcher, "device.setBypass", {{"deviceId", fixture.synth}, {"bypassed", true}});
    const auto eq =
        call (dispatcher, "device.addEffect", {{"trackId", "master"}, {"pluginId", "eq"}}).at ("device").at ("id");
    call (dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -3.0}});
    call (dispatcher, "automation.setPoints",
          {{"trackId", fixture.lead},
           {"target", "pan"},
           {"points", json::array ({{{"beat", 0}, {"value", -1.0}}, {{"beat", 4}, {"value", 1.0}}})}});
    call (dispatcher, "transport.setTimeSignature", {{"numerator", 3}, {"denominator", 4}});
    call (dispatcher, "version.save", {{"name", "lots"}}); // v3

    const auto result = diff (dispatcher, "v2", "v3");
    CHECK (kinds (result) == std::multiset<std::string>{"timeSignature", "trackRenamed", "trackMoved", "mixer:muted",
                                                        "mixer:soloed", "mixer:pan", "sendAdded", "clipNotes:noteCount",
                                                        "clipChanged:name", "clipChanged:muted", "clipMoved",
                                                        "clipAdded", "deviceBypass:bypassed", "deviceParameter:value",
                                                        "deviceAdded", "mixer:volumeDb", "automationAdded"});
    CHECK (result.at ("summary") ==
           "Time signature 4/4 to 3/4, 1 track renamed, 1 track moved, 1 volume change, 1 pan change, 1 mute change, "
           "1 solo change, 1 send added, 1 clip added, 1 clip moved, 2 clip changes, 1 clip with changed notes, 1 "
           "device added, 1 bypass change, 1 parameter change, 1 automation lane added.");

    const auto& renamed = changeOfKind (result, "trackRenamed");
    CHECK (renamed.at ("fromText") == "Bass");
    CHECK (renamed.at ("toText") == "Sub");
    const auto& moved = changeOfKind (result, "trackMoved");
    // Only one track of a swapped pair is reported: the one moved up.
    CHECK (moved.at ("trackId") == fixture.bass);
    CHECK (moved.at ("from") == 1.0);
    CHECK (moved.at ("to") == 0.0);
    const auto& notes = changeOfKind (result, "clipNotes");
    CHECK (notes.at ("clipId") == fixture.leadClip);
    CHECK (notes.at ("from") == 3.0);
    CHECK (notes.at ("to") == 4.0);
    const auto& clipMoved = changeOfKind (result, "clipMoved");
    CHECK (clipMoved.at ("trackId") == fixture.lead);
    CHECK (clipMoved.at ("fromText") == fixture.bass);
    CHECK (clipMoved.at ("toText") == fixture.lead);
    CHECK (clipMoved.at ("to") == 4.0);
    CHECK (changeOfKind (result, "clipAdded").at ("clipId") == newClip);
    const auto& parameter = changeOfKind (result, "deviceParameter");
    CHECK (parameter.at ("deviceId") == fixture.synth);
    CHECK (parameter.at ("parameterId") == "level");
    CHECK (parameter.at ("from").is_number());
    CHECK (parameter.at ("from") != parameter.at ("to"));
    CHECK (parameter.at ("to") == -12.0);
    const auto& device = changeOfKind (result, "deviceAdded");
    CHECK (device.at ("deviceId") == eq);
    CHECK (device.at ("trackId") == "master");
    CHECK (changeOfKind (result, "sendAdded").at ("returnTrackId") == reverb);
    CHECK (changeOfKind (result, "automationAdded").at ("target") == "pan");

    SECTION ("removals in the reverse direction")
    {
        const auto back = diff (dispatcher, "v3", "v2");
        const auto list = kinds (back);
        CHECK (list.count ("sendRemoved") == 1);
        CHECK (list.count ("clipRemoved") == 1);
        CHECK (list.count ("deviceRemoved") == 1);
        CHECK (list.count ("automationRemoved") == 1);
        CHECK (changeOfKind (back, "clipRemoved").at ("clipId") == newClip);
    }

    SECTION ("maxChanges bounds the list; changeCount and the summary still cover everything")
    {
        const auto bounded = diff (dispatcher, "v2", "v3", {{"maxChanges", 3}});
        CHECK (bounded.at ("changes").size() == 3);
        CHECK (bounded.at ("changeCount") == result.at ("changeCount"));
        CHECK (bounded.at ("truncated") == true);
        CHECK (bounded.at ("summary") == result.at ("summary"));
        for (std::size_t i = 0; i < 3; ++i)
            CHECK (bounded.at ("changes")[i] == result.at ("changes")[i]);
    }
}

TEST_CASE ("T-081 a removed track's contents are counted in its change, not listed", "[versions][diff]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    Fixture fixture (dispatcher);

    call (dispatcher, "track.delete", {{"trackId", fixture.lead}});
    const auto result = diff (dispatcher, "v1", "current");
    CHECK (kinds (result) == std::multiset<std::string>{"trackRemoved"});
    CHECK (changeOfKind (result, "trackRemoved").at ("description") ==
           "Track \"Lead\" (MIDI) removed (it had 1 clip, 1 device)");
    CHECK (result.at ("summary") == "1 track removed.");
}

TEST_CASE ("T-081 version.diff errors: unknown version, unsaved project, invalid maxChanges", "[versions][diff]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());

    SECTION ("a never-saved project has no versions")
    {
        call (dispatcher, "project.new");
        CHECK (failingCode (dispatcher, "version.diff", {{"from", "current"}, {"to", "current"}}) == ErrorCode::noPath);
    }

    SECTION ("unknown or malformed version ids")
    {
        Fixture fixture (dispatcher);
        for (const auto* id : {"v9", "../v1", "V1", ""})
        {
            INFO (id);
            CHECK (failingCode (dispatcher, "version.diff", {{"from", "v1"}, {"to", id}}) ==
                   ErrorCode::versionNotFound);
            CHECK (failingCode (dispatcher, "version.diff", {{"from", id}, {"to", "current"}}) ==
                   ErrorCode::versionNotFound);
        }
        CHECK (failingCode (dispatcher, "version.diff", {{"from", "v1"}, {"to", "v1"}, {"maxChanges", 0}}) ==
               ErrorCode::invalidParams);
        CHECK (failingCode (dispatcher, "version.diff", {{"from", "v1"}}) == ErrorCode::invalidParams);
    }
}

TEST_CASE ("T-081 diffStates: moving one of several items reports that item only", "[versions][diff]")
{
    vibe::versioning::DiffState from;
    for (const auto* id : {"1", "2", "3", "4"})
    {
        vibe::schema::Track track;
        track.id = id;
        track.name = std::string ("T") + id;
        from.project.tracks.push_back (track);
    }
    from.project.tempoBpm = 120.0;
    from.project.timeSignature = {4, 4};
    auto to = from;
    // 1 2 3 4 -> 2 3 4 1: only track 1 moved.
    std::rotate (to.project.tracks.begin(), to.project.tracks.begin() + 1, to.project.tracks.end());

    const auto result = vibe::versioning::diffStates (from, to);
    REQUIRE (result.changes.size() == 1);
    CHECK (result.changes[0].kind == vibe::schema::VersionChangeKind::trackMoved);
    CHECK (result.changes[0].trackId == "1");
    CHECK (result.changes[0].from == 0.0);
    CHECK (result.changes[0].to == 3.0);
    CHECK (result.summary == "1 track moved.");
    CHECK (vibe::versioning::diffStates (from, from).summary == "No changes");
}
