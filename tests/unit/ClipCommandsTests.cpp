// T-015: clip.createMidi / clip.delete / clip.move / clip.resize / notes.add / notes.remove / notes.list.
// AC1: each command changes project.get as its schema specifies (one test per command).
// AC2: each mutating command is undoable (notes.list is a read-only query and creates no undo step).
// The generic undo table in CommandDispatcherTests.cpp (T-005 AC3) covers the same commands as well.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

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

std::string projectJson (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").dump();
}

json clipsOf (CommandDispatcher& dispatcher, int trackIndex)
{
    return call (dispatcher, "project.get").at ("tracks").at (static_cast<std::size_t> (trackIndex)).at ("clips");
}

json notesOf (CommandDispatcher& dispatcher, const std::string& clipId)
{
    return call (dispatcher, "notes.list", {{"clipId", clipId}}).at ("notes");
}

std::string createTrack (CommandDispatcher& dispatcher, const std::string& kind, const std::string& name)
{
    return call (dispatcher, "track.create", {{"kind", kind}, {"name", name}})
        .at ("track")
        .at ("id")
        .get<std::string>();
}

json createClip (CommandDispatcher& dispatcher, const std::string& trackId, double start, double length)
{
    return call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", start}, {"length", length}})
        .at ("clip");
}

json note (int pitch, double start, double length, int velocity)
{
    return {{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", velocity}};
}

/** Everything the notes commands change: project.get plus notes.list of every clip. */
std::string fullState (CommandDispatcher& dispatcher)
{
    auto state = call (dispatcher, "project.get");
    json notes = json::object();
    for (const auto& track : state.at ("tracks"))
        for (const auto& clip : track.at ("clips"))
            notes[clip.at ("id").get<std::string>()] = notesOf (dispatcher, clip.at ("id").get<std::string>());
    return json{{"project", state}, {"notes", notes}}.dump();
}

/** Runs `method`, checks that edit.undo restores project.get and all notes byte-for-byte and edit.redo
    re-applies the change, as one undo step. Pumps the message loop between commands like the RPC server. */
void requireUndoable (CommandDispatcher& dispatcher, std::string_view method, const json& params)
{
    pumpMessageLoop();
    const auto before = fullState (dispatcher);
    const auto projectBefore = projectJson (dispatcher);
    call (dispatcher, method, params);
    const auto after = fullState (dispatcher);
    REQUIRE (after != before);
    CHECK (projectJson (dispatcher) != projectBefore); // the change is visible in project.get
    pumpMessageLoop();

    const auto undo = call (dispatcher, "edit.undo");
    CHECK (undo.at ("applied") == true);
    CHECK (undo.at ("description").get<std::string>() == method);
    CHECK (fullState (dispatcher) == before);
    pumpMessageLoop();
    CHECK (fullState (dispatcher) == before);

    const auto redo = call (dispatcher, "edit.redo");
    CHECK (redo.at ("applied") == true);
    CHECK (redo.at ("description").get<std::string>() == method);
    CHECK (fullState (dispatcher) == after);
    pumpMessageLoop();
    CHECK (fullState (dispatcher) == after);
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string midi;
    std::string midi2;
    std::string audio;

    Fixture()
    {
        call (dispatcher, "project.new");
        midi = createTrack (dispatcher, "midi", "Keys");
        midi2 = createTrack (dispatcher, "midi", "Bass");
        audio = createTrack (dispatcher, "audio", "Vox");
        pumpMessageLoop();
    }
};
} // namespace

TEST_CASE ("T-015 AC1 clip.createMidi adds a MIDI clip to its track in project.get", "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;

    SECTION ("defaults and ordering by start")
    {
        const auto first = createClip (d, f.midi, 8, 4);
        CHECK (first.at ("trackId") == f.midi);
        CHECK (first.at ("kind") == "midi");
        CHECK (first.at ("name") == "Keys"); // default: the track's name
        CHECK (first.at ("start") == 8.0);
        CHECK (first.at ("length") == 4.0);
        CHECK (first.at ("noteCount") == 0);
        CHECK_FALSE (first.at ("id").get<std::string>().empty());

        const auto named =
            call (d, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 8}, {"name", "Intro"}})
                .at ("clip");
        CHECK (named.at ("name") == "Intro");
        CHECK (named.at ("id") != first.at ("id"));

        // Ordered by start; clips that touch are fine; other tracks are untouched.
        const auto touching = createClip (d, f.midi, 12, 0.5);
        CHECK (clipsOf (d, 0) == json::array ({named, first, touching}));
        CHECK (clipsOf (d, 1) == json::array());
        CHECK (call (d, "track.list").at ("tracks").at (0).at ("clips") == clipsOf (d, 0));
    }

    SECTION ("fractional beats and other tempos read back exactly")
    {
        call (d, "project.new", {{"tempoBpm", 98.5}});
        const auto track = createTrack (d, "midi", "T");
        const auto clip = createClip (d, track, 1.0 / 3.0, 2.75);
        CHECK (clip.at ("start").get<double>() == Catch::Approx (1.0 / 3.0).margin (1e-9));
        CHECK (clip.at ("length") == 2.75);
        CHECK (clipsOf (d, 0).at (0) == clip);
        // The next clip can start exactly where the reported end is.
        const auto end = clip.at ("start").get<double>() + clip.at ("length").get<double>();
        CHECK (createClip (d, track, end, 1).at ("start").get<double>() == Catch::Approx (end).margin (1e-9));
    }

    SECTION ("errors change nothing")
    {
        createClip (d, f.midi, 4, 4);
        const auto before = projectJson (d);

        auto r = callExpectingError (d, "clip.createMidi", {{"trackId", f.audio}, {"start", 0}, {"length", 4}},
                                     ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.trackId");
        r = callExpectingError (d, "clip.createMidi", {{"trackId", "nope"}, {"start", 0}, {"length", 4}},
                                ErrorCode::trackNotFound);
        CHECK (r.error().data.at ("trackId") == "nope");
        r = callExpectingError (d, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 0}},
                                ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.length");
        r = callExpectingError (d, "clip.createMidi", {{"trackId", f.midi}, {"start", -1}, {"length", 1}},
                                ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.start");
        r = callExpectingError (d, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 1e12}},
                                ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.length");
        r = callExpectingError (d, "clip.createMidi",
                                {{"trackId", f.midi}, {"start", 0}, {"length", 1}, {"name", "  "}},
                                ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.name");
        r = callExpectingError (d, "clip.createMidi",
                                {{"trackId", f.midi}, {"start", 0}, {"length", 1}, {"name", std::string (65, 'x')}},
                                ErrorCode::invalidParams);

        // Overlap with the clip at 4..8, from either side or fully inside.
        for (const auto& [start, length] : std::vector<std::pair<double, double>>{{2, 3}, {7, 2}, {5, 1}, {0, 20}})
        {
            r = callExpectingError (d, "clip.createMidi", {{"trackId", f.midi}, {"start", start}, {"length", length}},
                                    ErrorCode::clipOverlap);
            CHECK (r.toJson().at ("error").at ("code") == "clip_overlap");
            CHECK (r.error().data.at ("clipId") == clipsOf (d, 0).at (0).at ("id"));
            CHECK (r.error().data.at ("trackId") == f.midi);
        }

        CHECK (projectJson (d) == before);
    }
}

TEST_CASE ("T-015 AC1 clip.delete removes the clip from project.get", "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = createClip (d, f.midi, 0, 4);
    const auto b = createClip (d, f.midi, 4, 4);

    CHECK (call (d, "clip.delete", {{"clipId", a.at ("id")}}) == json ({{"deletedClipId", a.at ("id")}}));
    CHECK (clipsOf (d, 0) == json::array ({b}));

    const auto before = projectJson (d);
    const auto r = callExpectingError (d, "clip.delete", {{"clipId", a.at ("id")}}, ErrorCode::clipNotFound);
    CHECK (r.toJson().at ("error").at ("code") == "clip_not_found");
    CHECK (r.error().data.at ("clipId") == a.at ("id"));
    callExpectingError (d, "clip.delete", {{"clipId", f.midi}}, ErrorCode::clipNotFound); // a track id is no clip
    CHECK (projectJson (d) == before);
}

TEST_CASE ("T-015 AC1 clip.move changes start and/or track in project.get", "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto clip = createClip (d, f.midi, 0, 4);
    const auto id = clip.at ("id").get<std::string>();
    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 90), note (64, 3.5, 2, 80)}}});
    const auto notes = notesOf (d, id);

    SECTION ("new start on the same track keeps length and notes")
    {
        const auto moved = call (d, "clip.move", {{"clipId", id}, {"start", 6.5}}).at ("clip");
        CHECK (moved.at ("start") == 6.5);
        CHECK (moved.at ("length") == 4.0);
        CHECK (moved.at ("id") == id);
        CHECK (clipsOf (d, 0) == json::array ({moved}));
        CHECK (notesOf (d, id) == notes);
    }

    SECTION ("to another MIDI track, with or without a new start")
    {
        auto moved = call (d, "clip.move", {{"clipId", id}, {"trackId", f.midi2}}).at ("clip");
        CHECK (moved.at ("trackId") == f.midi2);
        CHECK (moved.at ("start") == 0.0);
        CHECK (clipsOf (d, 0) == json::array());
        CHECK (clipsOf (d, 1) == json::array ({moved}));

        moved = call (d, "clip.move", {{"clipId", id}, {"trackId", f.midi}, {"start", 16}}).at ("clip");
        CHECK (moved.at ("trackId") == f.midi);
        CHECK (moved.at ("start") == 16.0);
        CHECK (clipsOf (d, 0) == json::array ({moved}));
        CHECK (clipsOf (d, 1) == json::array());
        CHECK (notesOf (d, id) == notes);
    }

    SECTION ("moving onto itself or to the same place is allowed; the latter changes nothing")
    {
        CHECK (call (d, "clip.move", {{"clipId", id}, {"start", 2}}).at ("clip").at ("start") == 2.0);
        pumpMessageLoop();
        const auto before = projectJson (d);
        CHECK (call (d, "clip.move", {{"clipId", id}, {"start", 2}, {"trackId", f.midi}}).at ("clip") ==
               clipsOf (d, 0).at (0));
        CHECK (call (d, "clip.move", {{"clipId", id}}).at ("clip") == clipsOf (d, 0).at (0));
        CHECK (projectJson (d) == before);
        // No undo step was added: one undo reverts the real move.
        CHECK (call (d, "edit.undo").at ("description") == "clip.move");
        CHECK (clipsOf (d, 0).at (0).at ("start") == 0.0);
    }

    SECTION ("errors change nothing")
    {
        const auto other = createClip (d, f.midi2, 4, 4);
        const auto before = projectJson (d);

        auto r = callExpectingError (d, "clip.move", {{"clipId", id}, {"trackId", f.audio}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.trackId");
        callExpectingError (d, "clip.move", {{"clipId", id}, {"trackId", "nope"}}, ErrorCode::trackNotFound);
        callExpectingError (d, "clip.move", {{"clipId", "nope"}, {"start", 1}}, ErrorCode::clipNotFound);
        r = callExpectingError (d, "clip.move", {{"clipId", id}, {"trackId", f.midi2}, {"start", 1}},
                                ErrorCode::clipOverlap);
        CHECK (r.error().data.at ("clipId") == other.at ("id"));
        callExpectingError (d, "clip.move", {{"clipId", id}, {"start", -2}}, ErrorCode::invalidParams);
        CHECK (projectJson (d) == before);
    }
}

TEST_CASE ("T-015 AC1 clip.resize changes the clip length in project.get", "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto clip = createClip (d, f.midi, 2, 4);
    const auto id = clip.at ("id").get<std::string>();
    const auto next = createClip (d, f.midi, 10, 2);
    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 90), note (62, 3, 1, 90)}}});
    const auto notes = notesOf (d, id);

    auto resized = call (d, "clip.resize", {{"clipId", id}, {"length", 8}}).at ("clip"); // touches `next`
    CHECK (resized.at ("start") == 2.0);
    CHECK (resized.at ("length") == 8.0);
    CHECK (clipsOf (d, 0) == json::array ({resized, next}));

    // Shorter: notes beyond the end are kept.
    resized = call (d, "clip.resize", {{"clipId", id}, {"length", 1.5}}).at ("clip");
    CHECK (resized.at ("length") == 1.5);
    CHECK (resized.at ("noteCount") == 2);
    CHECK (notesOf (d, id) == notes);

    const auto before = projectJson (d);
    auto r = callExpectingError (d, "clip.resize", {{"clipId", id}, {"length", 9}}, ErrorCode::clipOverlap);
    CHECK (r.error().data.at ("clipId") == next.at ("id"));
    r = callExpectingError (d, "clip.resize", {{"clipId", id}, {"length", 0}}, ErrorCode::invalidParams);
    CHECK (r.error().data.at ("path") == "params.length");
    callExpectingError (d, "clip.resize", {{"clipId", "nope"}, {"length", 1}}, ErrorCode::clipNotFound);
    CHECK (projectJson (d) == before);

    // Same length: no change, no undo step.
    pumpMessageLoop();
    CHECK (call (d, "clip.resize", {{"clipId", id}, {"length", 1.5}}).at ("clip") == resized);
    CHECK (call (d, "edit.undo").at ("description") == "clip.resize");
    CHECK (clipsOf (d, 0).at (0).at ("length") == 8.0);
}

TEST_CASE ("T-173 notes.add adds muted notes in one undo step", "[commands][notes]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();

    auto muted = note (60, 0, 1, 90);
    muted["muted"] = true;
    auto unmuted = note (62, 1, 1, 91);
    unmuted["muted"] = false;
    call (d, "notes.add", {{"clipId", id}, {"notes", {muted, unmuted, note (64, 2, 1, 92)}}});

    const auto notes = notesOf (d, id);
    REQUIRE (notes.size() == 3);
    CHECK (notes.at (0).at ("muted") == true);
    CHECK (notes.at (1).at ("muted") == false);
    CHECK (notes.at (2).at ("muted") == false);

    call (d, "notes.update", {{"clipId", id}, {"notes", {{{"id", notes.at (0).at ("id")}, {"muted", false}}}}});
    CHECK (notesOf (d, id).at (0).at ("muted") == false);
    call (d, "edit.undo");
    CHECK (notesOf (d, id) == notes);
    call (d, "edit.undo");
    CHECK (notesOf (d, id).empty());
    call (d, "edit.redo");
    CHECK (notesOf (d, id) == notes);
}

TEST_CASE ("T-015 AC1 notes.add adds notes with stable ids; project.get shows count and hash", "[commands][notes]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 4, 4).at ("id").get<std::string>();
    const auto clipBefore = clipsOf (d, 0).at (0);

    const auto added = call (d, "notes.add",
                             {{"clipId", id},
                              {"notes",
                               {note (64, 1, 0.5, 100),
                                {{"pitch", 60}, {"start", 0}, {"length", 1}}, // velocity defaults to 100
                                note (67, 3.75, 2, 1),
                                note (60, 0, 0.25, 127)}}})
                           .at ("noteIds");
    REQUIRE (added == json ({"n1", "n2", "n3", "n4"}));

    // notes.list: ordered by start, then pitch, then id; times relative to the clip start.
    CHECK (notesOf (d, id) == json::parse (R"([
        {"id":"n2","pitch":60,"start":0.0,"length":1.0,"velocity":100,"muted":false},
        {"id":"n4","pitch":60,"start":0.0,"length":0.25,"velocity":127,"muted":false},
        {"id":"n1","pitch":64,"start":1.0,"length":0.5,"velocity":100,"muted":false},
        {"id":"n3","pitch":67,"start":3.75,"length":2.0,"velocity":1,"muted":false}])"));

    const auto clipAfter = clipsOf (d, 0).at (0);
    CHECK (clipAfter.at ("noteCount") == 4);
    CHECK (clipAfter.at ("notesHash") != clipBefore.at ("notesHash"));
    CHECK (clipAfter.at ("start") == clipBefore.at ("start"));

    // New ids continue after the highest one.
    CHECK (call (d, "notes.add", {{"clipId", id}, {"notes", {note (72, 2, 1, 50)}}}).at ("noteIds") == json ({"n5"}));
    // An empty list is a no-op.
    CHECK (call (d, "notes.add", {{"clipId", id}, {"notes", json::array()}}).at ("noteIds") == json::array());

    SECTION ("an invalid note adds nothing")
    {
        const auto before = projectJson (d);
        auto r = callExpectingError (d, "notes.add",
                                     {{"clipId", id}, {"notes", {note (60, 0, 1, 100), note (61, 0, 0, 100)}}},
                                     ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.notes[1].length");
        r = callExpectingError (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 4, 1, 100)}}},
                                ErrorCode::invalidParams); // start == clip length
        CHECK (r.error().data.at ("path") == "params.notes[0].start");
        r = callExpectingError (d, "notes.add", {{"clipId", id}, {"notes", {note (128, 0, 1, 100)}}},
                                ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.notes[0].pitch");
        r = callExpectingError (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 0)}}},
                                ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.notes[0].velocity");
        callExpectingError (d, "notes.add", {{"clipId", "nope"}, {"notes", {note (60, 0, 1, 100)}}},
                            ErrorCode::clipNotFound);
        CHECK (projectJson (d) == before);
        CHECK (notesOf (d, id).size() == 5);
    }

    SECTION ("the hash depends only on the notes")
    {
        const auto other = createClip (d, f.midi2, 4, 4).at ("id").get<std::string>();
        call (d, "notes.add", {{"clipId", other}, {"notes", {note (64, 1, 0.5, 100)}}});
        const auto hashOf = [&d] (int track) { return clipsOf (d, track).at (0).at ("notesHash"); };
        CHECK (hashOf (1) != hashOf (0));
        CHECK (hashOf (1) != clipBefore.at ("notesHash"));
    }
}

TEST_CASE ("T-015 AC1 notes.remove removes notes by id", "[commands][notes]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();
    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 90), note (62, 1, 1, 90), note (64, 2, 1, 90)}}});
    const auto countAndHash = [&d]
    {
        const auto clip = clipsOf (d, 0).at (0);
        return std::make_pair (clip.at ("noteCount"), clip.at ("notesHash"));
    };
    const auto before = countAndHash();

    CHECK (call (d, "notes.remove", {{"clipId", id}, {"noteIds", {"n3", "n1", "n3"}}}).at ("removedNoteIds") ==
           json ({"n3", "n1"}));
    CHECK (notesOf (d, id) ==
           json::parse (R"([{"id":"n2","pitch":62,"start":1.0,"length":1.0,"velocity":90,"muted":false}])"));
    CHECK (countAndHash().first == 1);
    CHECK (countAndHash().second != before.second);

    // Ids are not reused for new notes.
    CHECK (call (d, "notes.add", {{"clipId", id}, {"notes", {note (65, 0, 1, 90)}}}).at ("noteIds") == json ({"n4"}));

    const auto state = projectJson (d);
    auto r =
        callExpectingError (d, "notes.remove", {{"clipId", id}, {"noteIds", {"n2", "n1"}}}, ErrorCode::noteNotFound);
    CHECK (r.toJson().at ("error").at ("code") == "note_not_found");
    CHECK (r.error().data == json ({{"clipId", id}, {"noteId", "n1"}}));
    callExpectingError (d, "notes.remove", {{"clipId", "nope"}, {"noteIds", {"n2"}}}, ErrorCode::clipNotFound);
    CHECK (projectJson (d) == state); // n2 was not removed either
    CHECK (notesOf (d, id).size() == 2);

    CHECK (call (d, "notes.remove", {{"clipId", id}, {"noteIds", json::array()}}).at ("removedNoteIds") ==
           json::array());
}

TEST_CASE ("T-015 AC1 notes.list is a read-only query", "[commands][notes]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();
    CHECK (call (d, "notes.list", {{"clipId", id}}) == json ({{"clipId", id}, {"notes", json::array()}}));

    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0.5, 1, 90)}}});
    pumpMessageLoop();
    const auto before = projectJson (d);
    CHECK (notesOf (d, id).size() == 1);
    CHECK (projectJson (d) == before);
    CHECK_FALSE (d.isMutating ("notes.list"));
    // Not an undo step: undo reverts notes.add.
    CHECK (call (d, "edit.undo").at ("description") == "notes.add");

    const auto r = callExpectingError (d, "notes.list", {{"clipId", "nope"}}, ErrorCode::clipNotFound);
    CHECK (r.error().data.at ("clipId") == "nope");
}

TEST_CASE ("T-015 AC2 each clip and notes command is undoable", "[commands][clips][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();
    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 90), note (62, 1, 1, 90)}}});

    SECTION ("clip.createMidi")
    {
        requireUndoable (d, "clip.createMidi", {{"trackId", f.midi}, {"start", 8}, {"length", 2}});
    }
    SECTION ("clip.delete (notes and note ids come back)")
    {
        requireUndoable (d, "clip.delete", {{"clipId", id}});
    }
    SECTION ("clip.move (start)")
    {
        requireUndoable (d, "clip.move", {{"clipId", id}, {"start", 3}});
    }
    SECTION ("clip.move (track)")
    {
        requireUndoable (d, "clip.move", {{"clipId", id}, {"trackId", f.midi2}});
    }
    SECTION ("clip.resize")
    {
        requireUndoable (d, "clip.resize", {{"clipId", id}, {"length", 2.5}});
    }
    SECTION ("notes.add")
    {
        requireUndoable (d, "notes.add", {{"clipId", id}, {"notes", {note (70, 2, 1, 64)}}});
    }
    SECTION ("notes.remove")
    {
        requireUndoable (d, "notes.remove", {{"clipId", id}, {"noteIds", {"n2"}}});
    }
    SECTION ("track.delete restores the track's clips and notes")
    {
        requireUndoable (d, "track.delete", {{"trackId", f.midi}});
    }
}

TEST_CASE ("T-015 clips and notes survive save and open", "[commands][clips][project][file]")
{
    Fixture f;
    auto& d = f.dispatcher;
    call (d, "project.new", {{"tempoBpm", 98.5}});
    const auto keys = createTrack (d, "midi", "Keys");
    const auto bass = createTrack (d, "midi", "Bass");
    const auto a = createClip (d, keys, 1.0 / 3.0, 4.2).at ("id").get<std::string>();
    const auto b = call (d, "clip.createMidi", {{"trackId", bass}, {"start", 16}, {"length", 8}, {"name", "Riff"}})
                       .at ("clip")
                       .at ("id")
                       .get<std::string>();
    call (d, "notes.add", {{"clipId", a}, {"notes", {note (60, 0.1, 1.0 / 3.0, 90), note (67, 3, 0.7, 12)}}});
    call (d, "notes.add", {{"clipId", b}, {"notes", {note (36, 0, 0.5, 127), note (38, 7.99, 4, 64)}}});
    call (d, "notes.remove", {{"clipId", b}, {"noteIds", {"n1"}}});
    pumpMessageLoop();

    const auto folder = f.testEngine.tempDir().file ("Clips.vibe");
    call (d, "project.save", {{"path", folder.getFullPathName().toStdString()}});
    const auto before = fullState (d); // after the save: includes the project path and name
    call (d, "project.new");
    call (d, "project.open", {{"path", folder.getFullPathName().toStdString()}});
    pumpMessageLoop();
    CHECK (fullState (d) == before);

    // Note ids keep counting after open (n1 was removed from clip b, n2 is taken).
    CHECK (call (d, "notes.add", {{"clipId", b}, {"notes", {note (40, 1, 1, 100)}}}).at ("noteIds") == json ({"n3"}));
    CHECK (call (d, "edit.undo").at ("description") == "notes.add");
    CHECK (fullState (d) == before);
}
