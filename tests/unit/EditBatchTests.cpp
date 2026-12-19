// T-028: edit.batch runs several undoable commands as one undo step, all-or-nothing.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

using nlohmann::json;
using vibe::commands::AccessLevel;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

std::string projectJson (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").dump();
}

json entry (std::string_view method, const json& params)
{
    return json{{"method", std::string (method)}, {"params", params}};
}

/** Description of the step edit.undo would revert next, without reverting it. */
std::string nextUndoDescription (CommandDispatcher& dispatcher)
{
    return dispatcher.context().project()->undoManager().getUndoDescription().toStdString();
}

/** A MIDI track with clips A (0..4, one note) and B (4..8), and an empty second MIDI track. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;
    std::string otherTrack;
    std::string clipA;
    std::string clipB;

    Fixture()
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        otherTrack = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        clipA = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 4}})
                    .at ("clip")
                    .at ("id")
                    .get<std::string>();
        call (dispatcher, "notes.add",
              {{"clipId", clipA},
               {"notes", json::array ({json{{"pitch", 60}, {"start", 1}, {"length", 1}, {"velocity", 100}}})}});
        clipB = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 4}, {"length", 4}})
                    .at ("clip")
                    .at ("id")
                    .get<std::string>();
        vibe::test::pumpMessageLoop();
    }
};

void requireError (const CommandResult& result, ErrorCode code)
{
    INFO (result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == code);
}
} // namespace

TEST_CASE ("T-028 edit.batch applies every command as one undo step", "[commands][batch][undo]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);

    // B moves out of the way first, then A takes its old place: each command sees the ones before it.
    const auto result =
        call (dispatcher, "edit.batch",
              {{"label", "Move clips"},
               {"commands", json::array ({entry ("clip.move", {{"clipId", f.clipB}, {"start", 8}}),
                                          entry ("clip.move", {{"clipId", f.clipA}, {"start", 4}}),
                                          entry ("notes.transpose", {{"clipId", f.clipA}, {"semitones", 12}})})}});
    const auto& results = result.at ("results");
    REQUIRE (results.size() == 3);
    CHECK (results[0].at ("clip").at ("start") == json (8));
    CHECK (results[1].at ("clip").at ("start") == json (4));
    CHECK (results[2].at ("notes").size() == 1);

    const auto after = projectJson (dispatcher);
    REQUIRE (after != before);
    vibe::test::pumpMessageLoop();
    CHECK (projectJson (dispatcher) == after);

    CHECK (call (dispatcher, "edit.undo") == json ({{"applied", true}, {"description", "Move clips"}}));
    CHECK (projectJson (dispatcher) == before);
    CHECK (nextUndoDescription (dispatcher) == "clip.createMidi"); // the setup, nothing in between

    CHECK (call (dispatcher, "edit.redo") == json ({{"applied", true}, {"description", "Move clips"}}));
    CHECK (projectJson (dispatcher) == after);
    CHECK (call (dispatcher, "edit.undo").at ("description") == "Move clips");
    CHECK (projectJson (dispatcher) == before);
}

TEST_CASE ("T-028 edit.batch without a label is named edit.batch", "[commands][batch][undo]")
{
    Fixture f;
    call (f.dispatcher, "edit.batch",
          {{"commands", json::array ({entry ("clip.delete", {{"clipId", f.clipA}}),
                                      entry ("clip.delete", {{"clipId", f.clipB}})})}});
    CHECK (call (f.dispatcher, "edit.undo").at ("description") == "edit.batch");
}

TEST_CASE ("T-028 a failing command rolls back the whole batch and adds no undo step", "[commands][batch][undo]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);

    SECTION ("unknown clip in the last entry")
    {
        const auto result = dispatcher.dispatch (
            "edit.batch", {{"commands", json::array ({entry ("clip.move", {{"clipId", f.clipB}, {"start", 12}}),
                                                      entry ("track.rename", {{"trackId", f.track}, {"name", "X"}}),
                                                      entry ("clip.delete", {{"clipId", "nope"}})})}});
        requireError (result, ErrorCode::clipNotFound);
        CHECK (result.error().data.at ("index") == 2);
        CHECK (result.error().data.at ("method").get<std::string>() == "clip.delete");
        CHECK (result.error().data.at ("clipId").get<std::string>() == "nope"); // the command's own data is kept
    }

    SECTION ("invalid params of an entry")
    {
        const auto result = dispatcher.dispatch (
            "edit.batch", {{"commands", json::array ({entry ("clip.move", {{"clipId", f.clipB}, {"start", 12}}),
                                                      entry ("clip.move", {{"clipId", f.clipA}, {"start", -1}})})}});
        requireError (result, ErrorCode::invalidParams);
        CHECK (result.error().data.at ("index") == 1);
        CHECK (result.error().data.at ("path").get<std::string>() == "params.commands[1].params.start");
        CHECK (result.error().data.at ("method").get<std::string>() == "clip.move");
    }

    SECTION ("overlap caused by an earlier entry")
    {
        const auto result = dispatcher.dispatch (
            "edit.batch", {{"commands", json::array ({entry ("clip.resize", {{"clipId", f.clipB}, {"length", 2}}),
                                                      entry ("clip.move", {{"clipId", f.clipA}, {"start", 3}})})}});
        requireError (result, ErrorCode::clipOverlap);
        CHECK (result.error().data.at ("index") == 1);
    }

    CHECK (projectJson (dispatcher) == before);
    vibe::test::pumpMessageLoop();
    CHECK (projectJson (dispatcher) == before);
    CHECK (nextUndoDescription (dispatcher) == "clip.createMidi");
    CHECK_FALSE (dispatcher.context().project()->undoManager().canRedo());
}

TEST_CASE ("T-028 edit.batch refuses commands that are not undoable or are batches", "[commands][batch]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);
    const auto valid = entry ("clip.move", {{"clipId", f.clipB}, {"start", 12}});

    for (const auto* method : {"edit.batch", "edit.undo", "edit.redo", "project.new", "project.open", "project.save",
                               "project.get", "project.render", "track.list", "notes.list", "clip.getPeaks",
                               "transport.play", "transport.stop", "transport.setPosition", "transport.get"})
    {
        INFO (method);
        const auto result =
            dispatcher.dispatch ("edit.batch", {{"commands", json::array ({valid, entry (method, json::object())})}});
        requireError (result, ErrorCode::invalidParams);
        CHECK (result.error().data.at ("index") == 1);
        CHECK (result.error().data.at ("path").get<std::string>() == "params.commands[1].method");
    }

    const auto unknown = dispatcher.dispatch (
        "edit.batch", {{"commands", json::array ({valid, entry ("clip.teleport", json::object())})}});
    requireError (unknown, ErrorCode::unknownCommand);
    CHECK (unknown.error().data.at ("index") == 1);

    CHECK (projectJson (dispatcher) == before);
    CHECK (nextUndoDescription (dispatcher) == "clip.createMidi");
}

TEST_CASE ("T-028 edit.batch validates its own params", "[commands][batch]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;

    const auto notArray = dispatcher.dispatch ("edit.batch", {{"commands", "clip.move"}});
    requireError (notArray, ErrorCode::invalidParams);
    CHECK (notArray.error().data.at ("path").get<std::string>() == "params.commands");

    const auto paramsNotObject = dispatcher.dispatch (
        "edit.batch", {{"commands", json::array ({json{{"method", "clip.delete"}, {"params", json::array()}}})}});
    requireError (paramsNotObject, ErrorCode::invalidParams);
    CHECK (paramsNotObject.error().data.at ("path").get<std::string>() == "params.commands[0].params");

    const auto missingMethod =
        dispatcher.dispatch ("edit.batch", {{"commands", json::array ({json{{"params", json::object()}}})}});
    requireError (missingMethod, ErrorCode::invalidParams);
}

TEST_CASE ("T-028 edit.batch is refused on a read-only connection", "[commands][batch][access]")
{
    Fixture f;
    const auto before = projectJson (f.dispatcher);
    for (const auto& params : {json{{"commands", json::array()}},
                               json{{"commands", json::array ({entry ("clip.delete", {{"clipId", f.clipA}})})}}})
    {
        const auto result = f.dispatcher.dispatch ("edit.batch", params, AccessLevel::read);
        requireError (result, ErrorCode::permissionDenied);
        CHECK (result.error().data.at ("method").get<std::string>() == "edit.batch");
    }
    CHECK (projectJson (f.dispatcher) == before);
}

TEST_CASE ("T-028 edit.batch accepts at most 256 commands", "[commands][batch]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);

    const auto renames = [&] (int count)
    {
        json commands = json::array();
        for (int i = 0; i < count; ++i)
            commands.push_back (entry ("track.rename", {{"trackId", f.track}, {"name", "N" + std::to_string (i)}}));
        return json{{"commands", commands}};
    };

    const auto tooMany = dispatcher.dispatch ("edit.batch", renames (257));
    requireError (tooMany, ErrorCode::limitExceeded);
    CHECK (tooMany.error().data.at ("limit") == 256);
    CHECK (projectJson (dispatcher) == before);

    const auto result = call (dispatcher, "edit.batch", renames (256));
    CHECK (result.at ("results").size() == 256);
    CHECK (call (dispatcher, "track.list").at ("tracks").at (0).at ("name").get<std::string>() == "N255");
    CHECK (call (dispatcher, "edit.undo").at ("description") == "edit.batch");
    CHECK (projectJson (dispatcher) == before);
}

TEST_CASE ("T-028 a batch that changes nothing adds no undo step", "[commands][batch][undo]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);

    CHECK (call (dispatcher, "edit.batch", {{"commands", json::array()}}) == json ({{"results", json::array()}}));
    call (dispatcher, "edit.batch",
          {{"label", "Nothing"},
           {"commands", json::array ({entry ("clip.move", {{"clipId", f.clipA}, {"start", 0}}),
                                      entry ("clip.resize", {{"clipId", f.clipB}, {"length", 4}})})}});

    CHECK (projectJson (dispatcher) == before);
    CHECK (nextUndoDescription (dispatcher) == "clip.createMidi");
}

TEST_CASE ("T-028 a failing batch leaves the redo history intact", "[commands][batch][undo]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    call (dispatcher, "clip.move", {{"clipId", f.clipB}, {"start", 10}});
    vibe::test::pumpMessageLoop();
    const auto moved = projectJson (dispatcher);
    call (dispatcher, "edit.undo");
    vibe::test::pumpMessageLoop();
    const auto undone = projectJson (dispatcher);
    REQUIRE (dispatcher.context().project()->undoManager().canRedo());

    // The first entry applies, the second fails: everything is rolled back.
    const auto result = dispatcher.dispatch (
        "edit.batch", {{"commands", json::array ({entry ("track.rename", {{"trackId", f.track}, {"name", "X"}}),
                                                  entry ("clip.delete", {{"clipId", "nope"}})})}});
    requireError (result, ErrorCode::clipNotFound);
    vibe::test::pumpMessageLoop();
    CHECK (projectJson (dispatcher) == undone);

    // The undone move can still be redone.
    REQUIRE (dispatcher.context().project()->undoManager().canRedo());
    call (dispatcher, "edit.redo");
    vibe::test::pumpMessageLoop();
    CHECK (projectJson (dispatcher) == moved);
}
