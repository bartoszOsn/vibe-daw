// T-019: notes.update / notes.quantize / notes.transpose.
// AC1: each command changes notes.list exactly as its schema specifies, out-of-range values are rejected with
//      invalid_params (one test per command).
// AC2: each command followed by edit.undo restores notes.list and project.get byte-for-byte (one undo step).
// AC3: notes.quantize with grid 1/16 (0.25 beats): 1.07 -> 1.0 at strength 1, -> 1.035 at strength 0.5.
// The generic undo table in CommandDispatcherTests.cpp (T-005 AC3) covers the same commands as well.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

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

std::string errorPath (const CommandResult& result)
{
    return result.error().data.at ("path").get<std::string>();
}

std::string projectJson (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").dump();
}

json notesOf (CommandDispatcher& dispatcher, const std::string& clipId)
{
    return call (dispatcher, "notes.list", {{"clipId", clipId}}).at ("notes");
}

/** The note with this id in notes.list. */
json noteById (CommandDispatcher& dispatcher, const std::string& clipId, const std::string& noteId)
{
    for (const auto& note : notesOf (dispatcher, clipId))
        if (note.at ("id").get<std::string>() == noteId)
            return note;
    FAIL ("no note " << noteId);
    return {};
}

json note (int pitch, double start, double length, int velocity)
{
    return {{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", velocity}};
}

/** project.get plus notes.list of every clip. */
std::string fullState (CommandDispatcher& dispatcher)
{
    auto state = call (dispatcher, "project.get");
    json notes = json::object();
    for (const auto& track : state.at ("tracks"))
        for (const auto& clip : track.at ("clips"))
            notes[clip.at ("id").get<std::string>()] = notesOf (dispatcher, clip.at ("id").get<std::string>());
    return json{{"project", state}, {"notes", notes}}.dump();
}

/** Description of the step edit.undo would revert (undoes it and redoes it again). */
std::string lastUndoStep (CommandDispatcher& dispatcher)
{
    const auto undo = call (dispatcher, "edit.undo");
    REQUIRE (undo.at ("applied") == true);
    call (dispatcher, "edit.redo");
    return undo.at ("description").get<std::string>();
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;
    std::string clip;

    /** One MIDI track with a clip at `clipStart` (4 beats long) and the given notes (ids n1, n2, ...). */
    explicit Fixture (const json& notes, double clipStart = 0.0)
    {
        // Pass json::array ({...}): with one element, json{note (...)} is that note object on MSVC, not an array.
        REQUIRE (notes.is_array());
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", clipStart}, {"length", 4}})
                   .at ("clip")
                   .at ("id")
                   .get<std::string>();
        if (!notes.empty())
            call (dispatcher, "notes.add", {{"clipId", clip}, {"notes", notes}});
        pumpMessageLoop();
    }
};
} // namespace

TEST_CASE ("T-019 AC1 notes.update changes pitch, start, length, velocity and mute of notes by id", "[commands][notes]")
{
    Fixture f (json::array ({note (60, 0, 1, 100), note (64, 1, 1, 90), note (67, 2, 1, 80)}));
    auto& d = f.dispatcher;
    const auto hashBefore = call (d, "project.get").at ("tracks").at (0).at ("clips").at (0).at ("notesHash");

    // Partial updates: only the given fields change; the result lists the changed notes in input order.
    const auto result = call (d, "notes.update",
                              {{"clipId", f.clip},
                               {"notes",
                                {{{"id", "n3"}, {"pitch", 72}, {"velocity", 127}},
                                 {{"id", "n1"}, {"start", 2.5}, {"length", 0.25}, {"muted", true}},
                                 {{"id", "n2"}, {"length", 3}}}}});
    CHECK (result == json::parse (R"({"notes":[
        {"id":"n3","pitch":72,"start":2.0,"length":1.0,"velocity":127,"muted":false},
        {"id":"n1","pitch":60,"start":2.5,"length":0.25,"velocity":100,"muted":true},
        {"id":"n2","pitch":64,"start":1.0,"length":3.0,"velocity":90,"muted":false}]})"));
    CHECK (notesOf (d, f.clip) == json::parse (R"([
        {"id":"n2","pitch":64,"start":1.0,"length":3.0,"velocity":90,"muted":false},
        {"id":"n3","pitch":72,"start":2.0,"length":1.0,"velocity":127,"muted":false},
        {"id":"n1","pitch":60,"start":2.5,"length":0.25,"velocity":100,"muted":true}])"));
    CHECK (call (d, "project.get").at ("tracks").at (0).at ("clips").at (0).at ("notesHash") != hashBefore);

    // Unmute; values are stored exactly as given (no rounding).
    call (d, "notes.update", {{"clipId", f.clip}, {"notes", {{{"id", "n1"}, {"muted", false}, {"start", 1.0 / 3.0}}}}});
    CHECK (noteById (d, f.clip, "n1").at ("muted") == false);
    CHECK (noteById (d, f.clip, "n1").at ("start") == 1.0 / 3.0);

    SECTION ("an update that changes nothing adds no undo step")
    {
        pumpMessageLoop();
        const auto state = fullState (d);
        CHECK (call (d, "notes.update", {{"clipId", f.clip}, {"notes", {{{"id", "n2"}, {"pitch", 64}}}}})
                   .at ("notes")
                   .size() == 1);
        call (d, "notes.update", {{"clipId", f.clip}, {"notes", json::array()}});
        CHECK (fullState (d) == state);
        CHECK (call (d, "edit.undo").at ("description").get<std::string>() == "notes.update");
        CHECK (noteById (d, f.clip, "n1").at ("muted") == true); // the undone step was the unmute
    }

    SECTION ("out-of-range and invalid values are rejected with invalid_params; nothing changes")
    {
        const auto state = fullState (d);
        const auto update = [&] (const json& second)
        { return json{{"clipId", f.clip}, {"notes", {{{"id", "n1"}, {"pitch", 50}}, second}}}; };

        auto r =
            callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"pitch", 128}}), ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].pitch");
        r = callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"pitch", -1}}), ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].pitch");
        r = callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"velocity", 0}}), ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].velocity");
        r = callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"velocity", 128}}),
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].velocity");
        r = callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"start", 4}}), ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].start"); // == clip length
        r = callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"start", -0.5}}), ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].start");
        r = callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"length", 0}}), ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].length");
        r = callExpectingError (d, "notes.update", update ({{"id", "n1"}, {"velocity", 5}}), ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.notes[1].id"); // listed twice
        r = callExpectingError (d, "notes.update", update ({{"id", "n2"}, {"colour", 3}}), ErrorCode::invalidParams);
        CHECK (errorPath (r).rfind ("params.notes[1]", 0) == 0); // unknown field

        r = callExpectingError (d, "notes.update", update ({{"id", "n9"}, {"pitch", 1}}), ErrorCode::noteNotFound);
        CHECK (r.error().data == json ({{"clipId", f.clip}, {"noteId", "n9"}}));
        callExpectingError (d, "notes.update", {{"clipId", "nope"}, {"notes", {{{"id", "n1"}, {"pitch", 1}}}}},
                            ErrorCode::clipNotFound);

        CHECK (fullState (d) == state);
    }
}

TEST_CASE ("T-019 AC1 notes.quantize snaps note starts and optionally ends to a song grid with a strength",
           "[commands][notes]")
{
    SECTION ("starts only: lengths are kept; halfway rounds to the later line; result in notes.list order")
    {
        Fixture f (json::array ({note (60, 1.07, 0.5, 100), note (62, 1.125, 0.3, 100), note (64, 2.0, 1, 100),
                                 note (65, 3.9, 1, 100), note (67, 0.6, 0.2, 100)}));
        auto& d = f.dispatcher;

        const auto result = call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}});
        CHECK (notesOf (d, f.clip) == json::parse (R"([
            {"id":"n5","pitch":67,"start":0.5,"length":0.2,"velocity":100,"muted":false},
            {"id":"n1","pitch":60,"start":1.0,"length":0.5,"velocity":100,"muted":false},
            {"id":"n2","pitch":62,"start":1.25,"length":0.3,"velocity":100,"muted":false},
            {"id":"n3","pitch":64,"start":2.0,"length":1.0,"velocity":100,"muted":false},
            {"id":"n4","pitch":65,"start":4.0,"length":1.0,"velocity":100,"muted":false}])"));
        CHECK (result.at ("notes") == notesOf (d, f.clip));
    }

    SECTION ("quantizeEnds snaps ends too; a note never collapses to zero length")
    {
        Fixture f (json::array ({note (60, 1.07, 0.9, 100), note (62, 2.0, 0.05, 100), note (64, 3.0, 0.6, 100)}));
        auto& d = f.dispatcher;

        call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}, {"quantizeEnds", true}});
        CHECK (notesOf (d, f.clip) == json::parse (R"([
            {"id":"n1","pitch":60,"start":1.0,"length":1.0,"velocity":100,"muted":false},
            {"id":"n2","pitch":62,"start":2.0,"length":0.25,"velocity":100,"muted":false},
            {"id":"n3","pitch":64,"start":3.0,"length":0.5,"velocity":100,"muted":false}])"));
    }

    SECTION ("quantizeEnds with strength 0.5 moves start and end halfway")
    {
        Fixture f (json::array ({note (60, 1.07, 0.9, 100)}));
        auto& d = f.dispatcher;

        call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}, {"strength", 0.5}, {"quantizeEnds", true}});
        const auto n1 = noteById (d, f.clip, "n1");
        CHECK (n1.at ("start") == 1.035);
        CHECK (n1.at ("length") == 0.95); // end 1.97 -> 1.985
    }

    SECTION ("only the listed notes move; omitted noteIds = all notes, empty list = none")
    {
        Fixture f (json::array ({note (60, 0.1, 1, 100), note (62, 1.1, 1, 100), note (64, 2.1, 1, 100)}));
        auto& d = f.dispatcher;

        CHECK (call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 1}, {"noteIds", {"n3", "n1", "n3"}}}) ==
               json::parse (R"({"notes":[
                   {"id":"n1","pitch":60,"start":0.0,"length":1.0,"velocity":100,"muted":false},
                   {"id":"n3","pitch":64,"start":2.0,"length":1.0,"velocity":100,"muted":false}]})"));
        CHECK (noteById (d, f.clip, "n2").at ("start") == 1.1);

        pumpMessageLoop();
        const auto state = fullState (d);
        CHECK (call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 1}, {"noteIds", json::array()}}) ==
               json ({{"notes", json::array()}}));
        CHECK (call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.5}, {"strength", 0}}).at ("notes").size() ==
               3);
        CHECK (fullState (d) == state);
        CHECK (lastUndoStep (d) == "notes.quantize"); // the first quantize; the no-ops added no step

        call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 1}});
        CHECK (noteById (d, f.clip, "n2").at ("start") == 1.0);
    }

    SECTION ("the grid is on the song timeline; starts never move before the clip start")
    {
        Fixture f (json::array ({note (60, 0.0, 1, 100), note (62, 0.5, 1, 100), note (64, 1.0, 1, 100)}), 0.1);
        auto& d = f.dispatcher;

        call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}});
        // Song positions 0.1 -> 0.0 (clamped to the clip start), 0.6 -> 0.5, 1.1 -> 1.0.
        CHECK (notesOf (d, f.clip) == json::parse (R"([
            {"id":"n1","pitch":60,"start":0.0,"length":1.0,"velocity":100,"muted":false},
            {"id":"n2","pitch":62,"start":0.4,"length":1.0,"velocity":100,"muted":false},
            {"id":"n3","pitch":64,"start":0.9,"length":1.0,"velocity":100,"muted":false}])"));
    }

    SECTION ("invalid parameters and unknown ids change nothing")
    {
        Fixture f (json::array ({note (60, 1.07, 1, 100)}));
        auto& d = f.dispatcher;
        const auto state = fullState (d);

        auto r = callExpectingError (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0}}, ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.grid");
        r = callExpectingError (d, "notes.quantize", {{"clipId", f.clip}, {"grid", -0.25}}, ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.grid");
        r = callExpectingError (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 64.5}}, ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.grid"); // grid is at most 64 beats
        r = callExpectingError (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}, {"strength", 1.5}},
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.strength");
        r = callExpectingError (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}, {"strength", -0.1}},
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.strength");
        r = callExpectingError (d, "notes.quantize", {{"clipId", f.clip}}, ErrorCode::invalidParams); // grid missing
        CHECK (r.error().message.find ("grid") != std::string::npos);
        r = callExpectingError (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}, {"noteIds", {"n1", "n7"}}},
                                ErrorCode::noteNotFound);
        CHECK (r.error().data == json ({{"clipId", f.clip}, {"noteId", "n7"}}));
        callExpectingError (d, "notes.quantize", {{"clipId", "nope"}, {"grid", 0.25}}, ErrorCode::clipNotFound);

        CHECK (fullState (d) == state);
    }
}

TEST_CASE ("T-019 AC1 notes.transpose shifts pitches by semitones and rejects results outside 0..127",
           "[commands][notes]")
{
    Fixture f (json::array ({note (60, 0, 1, 100), note (64, 1, 1, 100), note (115, 2, 1, 100)}));
    auto& d = f.dispatcher;

    CHECK (call (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 12}}) == json::parse (R"({"notes":[
        {"id":"n1","pitch":72,"start":0.0,"length":1.0,"velocity":100,"muted":false},
        {"id":"n2","pitch":76,"start":1.0,"length":1.0,"velocity":100,"muted":false},
        {"id":"n3","pitch":127,"start":2.0,"length":1.0,"velocity":100,"muted":false}]})"));

    CHECK (call (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", -5}, {"noteIds", {"n2", "n1", "n2"}}}) ==
           json::parse (R"({"notes":[
               {"id":"n1","pitch":67,"start":0.0,"length":1.0,"velocity":100,"muted":false},
               {"id":"n2","pitch":71,"start":1.0,"length":1.0,"velocity":100,"muted":false}]})"));
    CHECK (notesOf (d, f.clip) == json::parse (R"([
        {"id":"n1","pitch":67,"start":0.0,"length":1.0,"velocity":100,"muted":false},
        {"id":"n2","pitch":71,"start":1.0,"length":1.0,"velocity":100,"muted":false},
        {"id":"n3","pitch":127,"start":2.0,"length":1.0,"velocity":100,"muted":false}])"));

    SECTION ("0 semitones or an empty list changes nothing and adds no undo step")
    {
        pumpMessageLoop();
        const auto state = fullState (d);
        CHECK (call (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 0}}).at ("notes").size() == 3);
        CHECK (call (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 3}, {"noteIds", json::array()}}) ==
               json ({{"notes", json::array()}}));
        CHECK (fullState (d) == state);
        call (d, "edit.undo");
        CHECK (noteById (d, f.clip, "n1").at ("pitch") == 72); // undid the -5, not a no-op
    }

    SECTION ("out-of-range results are rejected with invalid_params (never clamped); nothing changes")
    {
        const auto state = fullState (d);

        auto r =
            callExpectingError (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 1}}, ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.semitones");
        CHECK (r.error().data.at ("noteId").get<std::string>() == "n3"); // 127 + 1
        r = callExpectingError (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", -68}},
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.semitones");
        CHECK (r.error().data.at ("noteId").get<std::string>() == "n1"); // 67 - 68, first in notes.list order
        r = callExpectingError (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 128}},
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.semitones");
        r = callExpectingError (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 0.5}},
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.semitones");
        r = callExpectingError (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 1}, {"noteIds", {"n1", "x"}}},
                                ErrorCode::noteNotFound);
        CHECK (r.error().data == json ({{"clipId", f.clip}, {"noteId", "x"}}));
        callExpectingError (d, "notes.transpose", {{"clipId", "nope"}, {"semitones", 1}}, ErrorCode::clipNotFound);

        // Transposing only the notes that fit works.
        CHECK (fullState (d) == state);
        call (d, "notes.transpose", {{"clipId", f.clip}, {"semitones", 56}, {"noteIds", {"n1", "n2"}}});
        CHECK (noteById (d, f.clip, "n2").at ("pitch") == 127);
    }
}

TEST_CASE ("T-019 AC2 each note editing command followed by edit.undo restores notes.list and project.get",
           "[commands][notes][undo]")
{
    Fixture f (json::array ({note (60, 0.1, 1, 90), note (62, 1.07, 0.9, 90), note (64, 2.3, 1, 90)}), 2.0);
    auto& d = f.dispatcher;

    // Runs the command, checks one undo step that restores notes.list and project.get byte-for-byte, and that
    // edit.redo re-applies it. Pumps the message loop between commands like the RPC server.
    const auto requireUndoable = [&d] (std::string_view method, const json& params)
    {
        pumpMessageLoop();
        const auto before = fullState (d);
        const auto projectBefore = projectJson (d);
        call (d, method, params);
        const auto after = fullState (d);
        const auto projectAfter = projectJson (d);
        REQUIRE (after != before);
        CHECK (projectAfter != projectBefore); // the change is visible in project.get (notesHash)
        pumpMessageLoop();

        const auto undo = call (d, "edit.undo");
        CHECK (undo.at ("applied") == true);
        CHECK (undo.at ("description").get<std::string>() == method);
        CHECK (projectJson (d) == projectBefore);
        CHECK (fullState (d) == before);
        pumpMessageLoop();
        CHECK (fullState (d) == before);

        const auto redo = call (d, "edit.redo");
        CHECK (redo.at ("applied") == true);
        CHECK (redo.at ("description").get<std::string>() == method);
        CHECK (fullState (d) == after);
        pumpMessageLoop();
        CHECK (fullState (d) == after);

        // Exactly one step: one more undo returns to `before`; the step before it is the fixture's notes.add.
        CHECK (call (d, "edit.undo").at ("description").get<std::string>() == method);
        CHECK (fullState (d) == before);
        CHECK (lastUndoStep (d) == "notes.add");
    };

    SECTION ("notes.update (all fields of several notes)")
    {
        requireUndoable ("notes.update", {{"clipId", f.clip},
                                          {"notes",
                                           {{{"id", "n1"}, {"pitch", 61}, {"start", 0.5}, {"length", 2}},
                                            {{"id", "n2"}, {"velocity", 1}, {"muted", true}},
                                            {{"id", "n3"}, {"start", 3.5}}}}});
    }
    SECTION ("notes.update (mute only)")
    {
        requireUndoable ("notes.update", {{"clipId", f.clip}, {"notes", {{{"id", "n2"}, {"muted", true}}}}});
    }
    SECTION ("notes.quantize (starts)")
    {
        requireUndoable ("notes.quantize", {{"clipId", f.clip}, {"grid", 0.25}});
    }
    SECTION ("notes.quantize (ends, strength, subset)")
    {
        requireUndoable (
            "notes.quantize",
            {{"clipId", f.clip}, {"grid", 0.5}, {"strength", 0.75}, {"quantizeEnds", true}, {"noteIds", {"n2", "n3"}}});
    }
    SECTION ("notes.transpose (all)")
    {
        requireUndoable ("notes.transpose", {{"clipId", f.clip}, {"semitones", -12}});
    }
    SECTION ("notes.transpose (subset)")
    {
        requireUndoable ("notes.transpose", {{"clipId", f.clip}, {"semitones", 7}, {"noteIds", {"n3"}}});
    }
}

TEST_CASE ("T-019 AC3 notes.quantize grid 1/16 moves 1.07 to 1.0 at strength 1 and to 1.035 at strength 0.5",
           "[commands][notes]")
{
    for (const double clipStart : {0.0, 4.0})
    {
        DYNAMIC_SECTION ("clip at beat " << clipStart)
        {
            Fixture f (json::array ({note (60, 1.07, 0.5, 100)}), clipStart);
            auto& d = f.dispatcher;
            constexpr double sixteenth = 0.25; // 1/16 note in beats (quarter notes)

            call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", sixteenth}, {"strength", 0.5}});
            CHECK (noteById (d, f.clip, "n1").at ("start") == 1.035); // exactly, rounded to 1e-9
            CHECK (noteById (d, f.clip, "n1").at ("length") == 0.5);

            call (d, "edit.undo");
            call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", sixteenth}}); // strength defaults to 1
            CHECK (noteById (d, f.clip, "n1").at ("start") == 1.0);

            call (d, "edit.undo");
            call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", sixteenth}, {"strength", 1}});
            CHECK (noteById (d, f.clip, "n1").at ("start") == 1.0);
            CHECK (noteById (d, f.clip, "n1").at ("length") == 0.5);
        }
    }
}

TEST_CASE ("T-019 AC1 notes.quantize halfway between grid lines rounds to the later line for non-binary grids",
           "[commands][notes]")
{
    for (const double clipStart : {0.0, 4.0})
    {
        DYNAMIC_SECTION ("clip at beat " << clipStart)
        {
            SECTION ("grid 0.1: 0.15 -> 0.2, 0.35 -> 0.4, 0.95 -> 1.0 (0.15 / 0.1 == 1.4999999999999998 in doubles)")
            {
                Fixture f (
                    json::array ({note (60, 0.15, 0.2, 100), note (62, 0.35, 0.3, 100), note (64, 0.95, 0.5, 100)}),
                    clipStart);
                auto& d = f.dispatcher;
                call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.1}});
                CHECK (noteById (d, f.clip, "n1").at ("start") == 0.2);
                CHECK (noteById (d, f.clip, "n2").at ("start") == 0.4);
                CHECK (noteById (d, f.clip, "n3").at ("start") == 1.0);

                call (d, "edit.undo");
                call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 0.1}, {"quantizeEnds", true}});
                // ends 0.35 -> 0.4, 0.65 -> 0.7, 1.45 -> 1.5 (also halfway, also the later line)
                CHECK (noteById (d, f.clip, "n1").at ("length") == 0.2);
                CHECK (noteById (d, f.clip, "n2").at ("length") == 0.3);
                CHECK (noteById (d, f.clip, "n3").at ("length") == 0.5);
            }
            SECTION ("grid 1/3 (1/8 triplets): 0.5 -> 2/3, 1.5 -> 5/3, 0.4 -> 1/3")
            {
                Fixture f (
                    json::array ({note (60, 0.5, 0.25, 100), note (62, 1.5, 0.25, 100), note (64, 0.4, 0.25, 100)}),
                    clipStart);
                auto& d = f.dispatcher;
                call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 1.0 / 3.0}});
                CHECK (noteById (d, f.clip, "n1").at ("start") == 0.666666667); // rounded to 1e-9
                CHECK (noteById (d, f.clip, "n2").at ("start") == 1.666666667);
                CHECK (noteById (d, f.clip, "n3").at ("start") == 0.333333333);
            }
        }
    }
}

TEST_CASE ("T-019 AC1 notes.quantize accepts grid up to 64 beats", "[commands][notes]")
{
    Fixture f (json::array ({note (60, 1.0, 0.5, 100)}));
    auto& d = f.dispatcher;
    call (d, "notes.quantize", {{"clipId", f.clip}, {"grid", 64}});
    CHECK (noteById (d, f.clip, "n1").at ("start") == 0.0);
}
