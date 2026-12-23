// T-028: clip.setStart moves only a clip's left edge; the content keeps its song position (review finding 1:
// notes hidden at or after the clip end must keep their song position too). Audio clips: AudioClipPropertiesTests.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    vibe::test::pumpMessageLoop();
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

json note (int pitch, double start, double length)
{
    return json{{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", 100}};
}

/** A MIDI track with clip "main" at 4..8 holding notes at clip beats 0 (pitch 60), 1 (62, crossing beat 1.5 when 1
    long), 2.5 (64) and 3 (65); then resized to 4..6, so the notes at 2.5 and 3 are hidden (song beats 6.5, 7). */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;
    std::string clip;

    Fixture()
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 4}, {"length", 4}})
                   .at ("clip")
                   .at ("id")
                   .get<std::string>();
        call (dispatcher, "notes.add",
              {{"clipId", clip},
               {"notes", json::array ({note (60, 0, 1), note (62, 1, 1), note (64, 2.5, 1), note (65, 3, 0.5)})}});
        call (dispatcher, "clip.resize", {{"clipId", clip}, {"length", 2}});
    }

    json clipJson()
    {
        const auto project = call (dispatcher, "project.get");
        for (const auto& t : project.at ("tracks"))
            for (const auto& c : t.at ("clips"))
                if (c.at ("id") == clip)
                    return c;
        FAIL ("clip not found");
        return {};
    }

    /** Song position of each note, by pitch. */
    std::map<int, double> songStarts()
    {
        const auto start = clipJson().at ("start").get<double>();
        std::map<int, double> result;
        const auto listed = call (dispatcher, "notes.list", {{"clipId", clip}});
        for (const auto& n : listed.at ("notes"))
            result[n.at ("pitch").get<int>()] = start + n.at ("start").get<double>();
        return result;
    }

    std::string snapshot()
    {
        return call (dispatcher, "project.get").dump() + call (dispatcher, "notes.list", {{"clipId", clip}}).dump();
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }
};
} // namespace

TEST_CASE ("T-028 clip.setStart extending a MIDI clip keeps every note, hidden ones too, at its song position",
           "[commands][set-start]")
{
    Fixture f;
    const auto before = f.snapshot();
    const auto steps = f.undoSteps();

    const auto result = call (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 2}});
    CHECK (result.at ("removedNoteIds").empty());
    CHECK (result.at ("clip").at ("start") == 2.0);
    CHECK (result.at ("clip").at ("length") == 4.0); // the end stays at beat 6
    CHECK (f.songStarts() == std::map<int, double>{{60, 4.0}, {62, 5.0}, {64, 6.5}, {65, 7.0}});
    CHECK (f.undoSteps() == steps + 1);

    // The hidden notes are still hidden (clip beats 4.5 and 5 >= length 4) and play at their old song position
    // when the clip is made longer again.
    call (f.dispatcher, "clip.resize", {{"clipId", f.clip}, {"length", 6}});
    CHECK (f.songStarts() == std::map<int, double>{{60, 4.0}, {62, 5.0}, {64, 6.5}, {65, 7.0}});
    call (f.dispatcher, "edit.undo");

    call (f.dispatcher, "edit.undo");
    CHECK (f.snapshot() == before);
}

TEST_CASE ("T-028 clip.setStart trimming a MIDI clip rebases hidden notes and removes notes before the new start",
           "[commands][set-start]")
{
    Fixture f;
    const auto before = f.snapshot();
    const auto steps = f.undoSteps();

    // New start 5.5: the note at 4 is removed, the note at 5..6 crosses the new start and is removed (as in
    // clip.split); the hidden notes keep their song positions.
    const auto result = call (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 5.5}});
    CHECK (result.at ("removedNoteIds") == json::array ({"n1", "n2"}));
    CHECK (result.at ("clip").at ("start") == 5.5);
    CHECK (result.at ("clip").at ("length") == 0.5);
    CHECK (result.at ("clip").at ("noteCount") == 2);
    CHECK (f.songStarts() == std::map<int, double>{{64, 6.5}, {65, 7.0}});
    CHECK (f.undoSteps() == steps + 1);

    // Made longer, the clip plays them where they were.
    call (f.dispatcher, "clip.resize", {{"clipId", f.clip}, {"length", 2.5}});
    CHECK (f.songStarts() == std::map<int, double>{{64, 6.5}, {65, 7.0}});
    call (f.dispatcher, "edit.undo");

    call (f.dispatcher, "edit.undo");
    CHECK (f.snapshot() == before);
}

TEST_CASE ("T-028 clip.setStart keeps a note that starts exactly at the new start, and round-trips exactly",
           "[commands][set-start]")
{
    Fixture f;
    call (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 5}});
    CHECK (f.songStarts() == std::map<int, double>{{62, 5.0}, {64, 6.5}, {65, 7.0}});
    const auto notes = call (f.dispatcher, "notes.list", {{"clipId", f.clip}}).at ("notes");
    CHECK (notes.at (0).at ("start") == 0.0);

    // Non-dyadic positions: extending by 0.3 and trimming back restores the note starts exactly.
    const auto trimmedNotes = notes.dump();
    call (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 4.7}});
    CHECK (call (f.dispatcher, "notes.list", {{"clipId", f.clip}}).at ("notes").at (0).at ("start") == 0.3);
    call (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 5}});
    CHECK (call (f.dispatcher, "notes.list", {{"clipId", f.clip}}).at ("notes").dump() == trimmedNotes);
}

TEST_CASE ("T-028 clip.setStart validation", "[commands][set-start]")
{
    Fixture f;
    // A clip before it on the same track: 0..3.
    const auto other = call (f.dispatcher, "clip.createMidi", {{"trackId", f.track}, {"start", 0}, {"length", 3}})
                           .at ("clip")
                           .at ("id")
                           .get<std::string>();
    const auto before = f.snapshot();
    const auto steps = f.undoSteps();

    SECTION ("unknown clip")
    {
        callExpectingError (f.dispatcher, "clip.setStart", {{"clipId", "nope"}, {"start", 1}}, ErrorCode::clipNotFound);
    }
    SECTION ("start at or after the clip end")
    {
        for (const double start : {6.0, 7.0})
        {
            const auto result = callExpectingError (f.dispatcher, "clip.setStart",
                                                    {{"clipId", f.clip}, {"start", start}}, ErrorCode::invalidParams);
            CHECK (result.error().data.at ("path") == "params.start");
        }
    }
    SECTION ("negative start (schema)")
    {
        const auto result = callExpectingError (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", -1}},
                                                ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.start");
    }
    SECTION ("overlap with the previous clip")
    {
        const auto result = callExpectingError (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 2.5}},
                                                ErrorCode::clipOverlap);
        CHECK (result.error().data.at ("clipId") == other);
    }
    SECTION ("the current start is a no-op without an undo step")
    {
        const auto result = call (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 4}});
        CHECK (result.at ("clip").at ("start") == 4.0);
    }

    CHECK (f.snapshot() == before);
    CHECK (f.undoSteps() == steps);

    // Touching the previous clip is fine.
    call (f.dispatcher, "clip.setStart", {{"clipId", f.clip}, {"start", 3}});
    CHECK (f.clipJson().at ("length") == 3.0);
}
