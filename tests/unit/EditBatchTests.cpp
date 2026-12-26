// T-028: edit.batch runs several undoable commands as one undo step, all-or-nothing.
// T-212: references to results of earlier commands.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <vector>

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

    for (const auto* method :
         {"edit.batch", "edit.undo", "edit.redo", "project.new", "project.open", "project.save", "project.get",
          "project.render", "track.list", "notes.list", "clip.getPeaks", "edit.getHistory", "transport.play",
          "transport.stop", "transport.setPosition", "transport.get"})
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

namespace
{
json ref (int command, std::string_view path)
{
    return json{{"$result", command}, {"path", std::string (path)}};
}
} // namespace

TEST_CASE ("T-212 AC1 a batch creates a track, a clip with notes and a moved copy by reference, as one undo step",
           "[commands][batch][undo][references]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);

    const auto note = [] (int pitch, const json& start)
    { return json{{"pitch", pitch}, {"start", start}, {"length", 1}, {"velocity", 100}}; };
    const auto result = call (
        dispatcher, "edit.batch",
        {{"label", "Build"},
         {"commands",
          json::array (
              {entry ("track.create", {{"kind", "midi"}, {"name", "$[0.clip.id]"}}),
               entry ("clip.createMidi", {{"trackId", ref (0, "track.id")}, {"start", 2}, {"length", 4}}),
               // A number, inside an array of objects.
               entry ("notes.add", {{"clipId", ref (1, "clip.id")},
                                    {"notes", json::array ({note (60, 0), note (64, ref (1, "clip.start"))})}}),
               entry ("clip.duplicate", {{"clipId", ref (1, "clip.id")}, {"start", 1000}}),
               entry ("clip.move", {{"clipId", ref (3, "clip.id")}, {"start", 8}, {"trackId", ref (0, "track.id")}}),
               // A whole list, and one item of a list as an item of a list.
               entry ("notes.transpose",
                      {{"clipId", ref (1, "clip.id")}, {"noteIds", ref (2, "noteIds")}, {"semitones", 12}}),
               entry ("notes.remove",
                      {{"clipId", ref (1, "clip.id")}, {"noteIds", json::array ({ref (2, "noteIds[1]")})}}),
               entry ("track.duplicate", {{"trackIds", json::array ({ref (0, "track.id")})}}),
               entry ("clip.delete", {{"clipId", ref (7, "tracks[0].clips[1].id")}}),
               entry ("clip.update",
                      {{"clipId", ref (7, "tracks.0.clips.0.id")}, {"name", ref (0, "track.name")}})})}});
    const auto& results = result.at ("results");
    REQUIRE (results.size() == 10);

    const auto after = json::parse (projectJson (dispatcher));
    REQUIRE (after.at ("tracks").size() == 4);
    const auto& track = after.at ("tracks")[2];
    CHECK (track.at ("id") == results[0].at ("track").at ("id"));
    CHECK (track.at ("name") == "$[0.clip.id]"); // text is never a reference
    REQUIRE (track.at ("clips").size() == 2);
    CHECK (track.at ("clips")[0].at ("id") == results[1].at ("clip").at ("id"));
    CHECK (track.at ("clips")[1].at ("id") == results[3].at ("clip").at ("id"));
    CHECK (track.at ("clips")[1].at ("start") == 8);
    const auto notesOf = [&] (const json& clip)
    { return call (dispatcher, "notes.list", {{"clipId", clip.at ("id")}}).at ("notes"); };
    const auto notes = notesOf (track.at ("clips")[0]);
    REQUIRE (notes.size() == 1);
    CHECK (notes[0].at ("pitch") == 72);
    const auto copied = notesOf (track.at ("clips")[1]);
    REQUIRE (copied.size() == 2);
    CHECK (copied[1].at ("start") == 2);
    const auto& copy = after.at ("tracks")[3];
    REQUIRE (copy.at ("clips").size() == 1);
    CHECK (copy.at ("clips")[0].at ("name") == "$[0.clip.id]");

    vibe::test::pumpMessageLoop();
    CHECK (call (dispatcher, "edit.undo").at ("description") == "Build");
    CHECK (projectJson (dispatcher) == before);
    CHECK (nextUndoDescription (dispatcher) == "clip.createMidi");
    call (dispatcher, "edit.redo");
    CHECK (json::parse (projectJson (dispatcher)) == after);
}

TEST_CASE ("T-212 AC2 a wrong reference fails with invalid_params, says what there is and rolls back",
           "[commands][batch][undo][references]")
{
    struct Case
    {
        const char* name;
        json clipId; ///< of clip.move, the third of four commands
        std::vector<std::string> said;
    };
    // Command 0 returns {clip}, command 1 {noteIds}.
    const auto wrong = GENERATE_COPY (values<Case> ({
        {"later command", ref (3, "clip.id"), {"$result 3 is not an earlier command", "0 to 1"}},
        {"itself", ref (2, "clip.id"), {"$result 2 is not an earlier command", "0 to 1"}},
        {"missing command", ref (4, "clip.id"), {"$result 4 does not exist, the batch has 4 commands", "0 to 1"}},
        {"negative", ref (-1, "clip.id"), {"$result must be the position", "got -1"}},
        {"not a position", {{"$result", "0"}, {"path", "clip.id"}}, {"$result must be the position", "got \"0\""}},
        {"unknown field at the top", ref (0, "track.id"), {"command 0 (clip.duplicate)", "an object with clip"}},
        {"unknown field", ref (0, "clip.name.x"), {"there is no \"clip.name.x\"", "clip.name in", "is \"MIDI"}},
        {"unknown field below", ref (0, "clip.ident"), {"there is no \"clip.ident\"", "id,", "trackId"}},
        {"position too large", ref (1, "noteIds[2]"), {"there is no \"noteIds[2]\"", "a list of 1 item"}},
        {"field of a list", ref (1, "noteIds.id"), {"there is no \"noteIds.id\"", "a list of 1 item"}},
        {"position in an object", ref (0, "[0]"), {"there is no \"[0]\"", "an object with clip"}},
        {"badly written", ref (0, "clip..id"), {"is not written like", "trackId"}},
        {"badly written position", ref (0, "clip[id]"), {"is not written like", "trackId"}},
        {"no path", {{"$result", 0}}, {"needs a path", "an object with clip"}},
        {"path of a wrong type", {{"$result", 0}, {"path", 1}}, {"needs a path", "an object with clip"}},
        {"something else", {{"$result", 0}, {"path", "clip.id"}, {"x", 1}}, {"has only $result and path"}},
        {"object for a string", ref (0, "clip"), {"\"clip\" in the result of command 0", "trackId"}},
        {"number for a string", ref (0, "clip.start"), {"\"clip.start\" in the result", "is 20", "trackId"}},
        {"list for a string", ref (1, "noteIds"), {"\"noteIds\" in the result", "a list of 1 item"}},
    }));
    INFO (wrong.name);

    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);
    const auto result = dispatcher.dispatch (
        "edit.batch",
        {{"commands",
          json::array (
              {entry ("clip.duplicate", {{"clipId", f.clipA}, {"start", 20}}),
               entry ("notes.add",
                      {{"clipId", f.clipA},
                       {"notes", json::array ({json{{"pitch", 62}, {"start", 0}, {"length", 1}, {"velocity", 100}}})}}),
               entry ("clip.move", {{"clipId", wrong.clipId}, {"start", 40}}),
               entry ("clip.duplicate", {{"clipId", f.clipA}, {"start", 60}})})}});
    requireError (result, ErrorCode::invalidParams);
    CHECK (result.error().data.at ("index") == 2);
    CHECK (result.error().data.at ("method") == "clip.move");
    CHECK (result.error().data.at ("path") == "params.commands[2].params.clipId");
    for (const auto& text : wrong.said)
    {
        INFO (text);
        CHECK (result.error().message.find (text) != std::string::npos);
    }
    CHECK (projectJson (dispatcher) == before);
    CHECK (nextUndoDescription (dispatcher) == "clip.createMidi");
    CHECK_FALSE (dispatcher.context().project()->undoManager().canRedo());
}

TEST_CASE ("T-212 AC2 wrong references elsewhere", "[commands][batch][references]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);
    const auto errorOf = [&] (const json& commands)
    {
        const auto result = dispatcher.dispatch ("edit.batch", {{"commands", commands}});
        requireError (result, ErrorCode::invalidParams);
        CHECK (projectJson (dispatcher) == before);
        return result.error();
    };

    const auto first = errorOf (json::array ({entry ("clip.delete", {{"clipId", ref (0, "clip.id")}})}));
    CHECK (first.message.find ("this is the first command") != std::string::npos);

    // The path of the message leads into arrays, and to a value of the wrong type inside of what was inserted.
    const auto rename = entry ("track.rename", {{"trackId", f.track}, {"name", "X"}});
    const auto inArray = errorOf (
        json::array ({rename, entry ("track.duplicate", {{"trackIds", json::array ({f.track, ref (0, "track.x")})}})}));
    CHECK (inArray.data.at ("path") == "params.commands[1].params.trackIds[1]");
    const auto inside =
        errorOf (json::array ({rename, entry ("track.duplicate", {{"trackIds", ref (0, "track.clips")}})}));
    CHECK (inside.data.at ("path") == "params.commands[1].params.trackIds[0]");
    CHECK (inside.message.find ("\"track.clips\" in the result of command 0 (track.rename)") != std::string::npos);

    const auto allParams = errorOf (json::array ({rename, entry ("track.delete", ref (0, "track"))}));
    CHECK (allParams.data.at ("path") == "params.commands[1].params");
}

TEST_CASE ("T-212 AC3 a batch with references needs full access and cannot hold a gesture",
           "[commands][batch][access][references]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);
    const auto rename = entry ("track.rename", {{"trackId", f.track}, {"name", "X"}});

    const json byReference{
        {"commands", json::array ({rename, entry ("track.delete", {{"trackId", ref (0, "track.id")}})})}};
    requireError (dispatcher.dispatch ("edit.batch", byReference, AccessLevel::read), ErrorCode::permissionDenied);

    for (const auto& gesture : {ref (0, "track"), json{{"id", ref (0, "track.id")}, {"phase", "begin"}}})
    {
        const auto result = dispatcher.dispatch (
            "edit.batch",
            {{"commands",
              json::array ({rename, entry ("mixer.setVolume",
                                           {{"trackId", f.track}, {"volumeDb", -3}, {"gesture", gesture}})})}});
        requireError (result, ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.commands[1].params.gesture");
    }
    // A command is named by its text only, so the checks of the commands themselves see all of them.
    requireError (
        dispatcher.dispatch ("edit.batch", {{"commands", json::array ({rename, json{{"method", ref (0, "track.name")},
                                                                                    {"params", json::object()}}})}}),
        ErrorCode::invalidParams);
    CHECK (projectJson (dispatcher) == before);
}

TEST_CASE ("T-212 AC2 an id of the wrong kind of object keeps its error, which names the reference",
           "[commands][batch][references]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    const auto before = projectJson (dispatcher);
    const auto rename = entry ("track.rename", {{"trackId", f.track}, {"name", "X"}});
    const auto errorOf = [&] (const json& second, ErrorCode code)
    {
        const auto result = dispatcher.dispatch ("edit.batch", {{"commands", json::array ({rename, second})}});
        requireError (result, code);
        CHECK (projectJson (dispatcher) == before);
        return result.error().message;
    };
    const auto trackId = ref (0, "track.id");

    const auto clip = errorOf (entry ("clip.move", {{"clipId", trackId}, {"start", 40}, {"trackId", trackId}}),
                               ErrorCode::clipNotFound);
    INFO (clip);
    CHECK (clip.find ("(params.clipId: \"track.id\" in the result of command 0 (track.rename) is") !=
           std::string::npos);

    const auto note = errorOf (entry ("notes.remove", {{"clipId", f.clipA}, {"noteIds", json::array ({"1", trackId})}}),
                               ErrorCode::noteNotFound);
    INFO (note);
    // "1" may be the first id that does not exist; then there is nothing to add.
    CHECK ((note.find ("with id \"" + f.track + "\"") == std::string::npos ||
            note.find ("params.noteIds[1]") != std::string::npos));

    // An id that was written out is not explained.
    const auto literal = errorOf (entry ("clip.move", {{"clipId", "nope"}, {"start", 40}, {"trackId", trackId}}),
                                  ErrorCode::clipNotFound);
    CHECK (literal.find ("in the result of") == std::string::npos);
}

TEST_CASE ("T-212 what the references of a batch insert is limited", "[commands][batch][references]")
{
    Fixture f;
    auto& dispatcher = f.dispatcher;
    auto notes = json::array();
    for (int i = 0; i < 2000; ++i)
        notes.push_back ({{"pitch", 60}, {"start", i * 0.001}, {"length", 0.5}, {"velocity", 100}});
    call (dispatcher, "notes.add", {{"clipId", f.clipB}, {"notes", notes}});
    vibe::test::pumpMessageLoop();
    const auto before = projectJson (dispatcher);
    const auto transposeAll = entry ("notes.transpose", {{"clipId", f.clipB}, {"semitones", 1}});
    const auto refused = [&] (const json& commands, const std::string& path, std::size_t limit)
    {
        const auto result = dispatcher.dispatch ("edit.batch", {{"commands", commands}});
        REQUIRE_FALSE (result.ok());
        const auto& error = result.error();
        INFO (error.message.substr (0, 500));
        CHECK (error.code == ErrorCode::invalidParams);
        CHECK (error.data.at ("path").get<std::string>().rfind (path, 0) == 0);
        CHECK (error.data.at ("limit") == limit);
        CHECK (error.message.find ("use several batches") != std::string::npos);
        CHECK (projectJson (dispatcher) == before);
    };
    constexpr std::size_t mostBytes = 4 * 1024 * 1024;
    constexpr std::size_t mostReferences = 10'000;

    SECTION ("large values in one command, also in an unknown param")
    {
        const std::vector<json> many (300, ref (0, "notes"));
        refused (json::array ({transposeAll, entry ("track.rename", {{"trackId", f.track}, {"x", many}})}),
                 "params.commands[1].params.x[", mostBytes);
    }
    SECTION ("the values of all commands count together")
    {
        auto commands = json::array ({entry ("notes.add", {{"clipId", f.clipA}, {"notes", notes}})});
        for (int i = 0; i < 20; ++i)
            commands.push_back (
                entry ("notes.transpose", {{"clipId", f.clipA}, {"noteIds", ref (0, "noteIds")}, {"semitones", 0}}));
        // Fits if it is alone.
        const std::vector<json> many (19, ref (1, "notes"));
        const auto last = [&] (std::size_t count)
        {
            auto all = json::array();
            for (std::size_t i = 0; i < count; ++i)
                all.push_back (commands[i]);
            all.push_back (entry ("track.rename", {{"trackId", f.track}, {"x", many}}));
            return dispatcher.dispatch ("edit.batch", {{"commands", all}}).error();
        };
        CHECK_FALSE (last (2).data.contains ("limit")); // only the unknown param is wrong
        CHECK (last (commands.size()).data.at ("limit") == mostBytes);
        CHECK (projectJson (dispatcher) == before);
    }
    SECTION ("a long name around references")
    {
        const std::string name (1024 * 1024, 'x');
        const std::vector<json> many (10, ref (0, "track.id"));
        refused (json::array ({entry ("track.rename", {{"trackId", f.track}, {"name", "X"}}),
                               entry ("track.rename", {{"trackId", f.track}, {name, many}})}),
                 "params.commands[1].params.xxx", mostBytes);
    }
    SECTION ("many references, counted over all commands")
    {
        const auto idsOf = [] (std::size_t count) { return std::vector<json> (count, ref (0, "notes[0].id")); };
        const auto transpose = [&] (std::size_t count)
        { return entry ("notes.transpose", {{"clipId", f.clipB}, {"noteIds", idsOf (count)}, {"semitones", 1}}); };
        refused (json::array ({transposeAll, transpose (mostReferences / 2), transpose (mostReferences / 2 + 1)}),
                 "params.commands[2].params.noteIds[5000]", mostReferences);
    }
    SECTION ("a large real batch has room")
    {
        auto commands = json::array ({transposeAll, entry ("notes.add", {{"clipId", f.clipA}, {"notes", notes}})});
        for (int i = 0; i < 8; ++i)
            commands.push_back (
                entry ("notes.transpose",
                       {{"clipId", f.clipA}, {"noteIds", ref (1, "noteIds")}, {"semitones", i % 2 == 0 ? 1 : -1}}));
        CHECK (call (dispatcher, "edit.batch", {{"commands", commands}}).at ("results").size() == commands.size());
    }
}
