// T-009: track.create / track.delete / track.rename / track.list / track.move.
// AC1: each command changes project.get as its schema specifies. AC2: each mutating command is undoable
// (track.list is a read-only query and must not create an undo step). The generic undo table in
// CommandDispatcherTests.cpp (T-005 AC3) covers the same commands byte-for-byte as well.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>
#include <vector>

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

json tracks (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").at ("tracks");
}

std::string projectJson (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").dump();
}

std::vector<std::string> names (const json& trackArray)
{
    std::vector<std::string> result;
    for (const auto& track : trackArray)
        result.push_back (track.at ("name").get<std::string>());
    return result;
}

std::string createTrack (CommandDispatcher& dispatcher, const json& params)
{
    return call (dispatcher, "track.create", params).at ("track").at ("id").get<std::string>();
}

/** Runs `method`, checks edit.undo restores project.get byte-for-byte and edit.redo re-applies it. */
void requireUndoable (CommandDispatcher& dispatcher, std::string_view method, const json& params)
{
    const auto before = projectJson (dispatcher);
    call (dispatcher, method, params);
    const auto after = projectJson (dispatcher);
    REQUIRE (after != before);

    const auto undo = call (dispatcher, "edit.undo");
    CHECK (undo.at ("applied") == true);
    CHECK (undo.at ("description").get<std::string>() == method);
    CHECK (projectJson (dispatcher) == before);

    const auto redo = call (dispatcher, "edit.redo");
    CHECK (redo.at ("applied") == true);
    CHECK (redo.at ("description").get<std::string>() == method);
    CHECK (projectJson (dispatcher) == after);
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};

    Fixture() { call (dispatcher, "project.new"); }
};
} // namespace

TEST_CASE ("T-009 AC1 track.create adds a midi or audio track to project.get", "[commands][tracks]")
{
    Fixture f;
    auto& d = f.dispatcher;

    SECTION ("defaults: appended, Ableton-style numbered names per kind")
    {
        const auto midi = call (d, "track.create", {{"kind", "midi"}}).at ("track");
        CHECK (midi.at ("kind") == "midi");
        CHECK (midi.at ("name") == "MIDI 1");
        CHECK_FALSE (midi.at ("id").get<std::string>().empty());

        const auto audio = call (d, "track.create", {{"kind", "audio"}}).at ("track");
        CHECK (audio.at ("kind") == "audio");
        CHECK (audio.at ("name") == "Audio 1");

        const auto midi2 = call (d, "track.create", {{"kind", "midi"}}).at ("track");
        CHECK (midi2.at ("name") == "MIDI 2");

        // project.get lists exactly the created tracks, top to bottom, as returned.
        CHECK (tracks (d) == json::array ({midi, audio, midi2}));
        CHECK (midi.at ("id") != audio.at ("id"));
        CHECK (audio.at ("id") != midi2.at ("id"));

        // Numbering fills the lowest free number.
        call (d, "track.delete", {{"trackId", midi.at ("id")}});
        CHECK (call (d, "track.create", {{"kind", "midi"}}).at ("track").at ("name") == "MIDI 1");
    }

    SECTION ("explicit name and index")
    {
        createTrack (d, {{"kind", "audio"}, {"name", "A"}});
        createTrack (d, {{"kind", "audio"}, {"name", "B"}});
        createTrack (d, {{"kind", "midi"}, {"name", "Top"}, {"index", 0}});
        createTrack (d, {{"kind", "midi"}, {"name", "Middle"}, {"index", 2}});
        createTrack (d, {{"kind", "audio"}, {"name", "End"}, {"index", 4}}); // index == count appends
        CHECK (names (tracks (d)) == std::vector<std::string>{"Top", "A", "Middle", "B", "End"});
        CHECK (tracks (d).at (0).at ("kind") == "midi");
        CHECK (call (d, "track.list").at ("tracks") == tracks (d));
    }

    SECTION ("a name with non-ASCII text and the maximum length is kept exactly")
    {
        const std::string utf8 = "Bas\xc5\x82 \xf0\x9f\x8e\xb8";
        CHECK (call (d, "track.create", {{"kind", "audio"}, {"name", utf8}}).at ("track").at ("name") == utf8);

        const std::string longest (vibe::model::maxTrackNameLength, 'x');
        CHECK (call (d, "track.create", {{"kind", "audio"}, {"name", longest}}).at ("track").at ("name") == longest);
    }

    SECTION ("invalid params change nothing")
    {
        createTrack (d, {{"kind", "audio"}});
        const auto before = projectJson (d);

        auto r = callExpectingError (d, "track.create", {{"kind", "audio"}, {"index", 2}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.index");
        r = callExpectingError (d, "track.create", {{"kind", "audio"}, {"index", -1}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.index");
        r = callExpectingError (d, "track.create", {{"kind", "audio"}, {"name", ""}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.name");
        callExpectingError (d, "track.create", {{"kind", "audio"}, {"name", "   "}}, ErrorCode::invalidParams);
        callExpectingError (d, "track.create", {{"kind", "audio"}, {"name", "Track 3"}}, ErrorCode::invalidParams);
        callExpectingError (d, "track.create",
                            {{"kind", "audio"}, {"name", std::string (vibe::model::maxTrackNameLength + 1, 'x')}},
                            ErrorCode::invalidParams);
        r = callExpectingError (d, "track.create", {{"kind", "bus"}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.kind");
        callExpectingError (d, "track.create", json::object(), ErrorCode::invalidParams);

        CHECK (projectJson (d) == before);
    }
}

TEST_CASE ("T-009 AC1 track.delete removes the track from project.get", "[commands][tracks]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = createTrack (d, {{"kind", "midi"}, {"name", "A"}});
    const auto b = createTrack (d, {{"kind", "audio"}, {"name", "B"}});
    const auto c = createTrack (d, {{"kind", "midi"}, {"name", "C"}});

    CHECK (call (d, "track.delete", {{"trackId", b}}) == json ({{"deletedTrackId", b}}));
    CHECK (names (tracks (d)) == std::vector<std::string>{"A", "C"});
    CHECK (tracks (d).at (1).at ("id") == c);

    call (d, "track.delete", {{"trackId", a}});
    call (d, "track.delete", {{"trackId", c}});
    CHECK (tracks (d) == json::array());

    SECTION ("unknown id: track_not_found with the id, nothing changes")
    {
        createTrack (d, {{"kind", "audio"}});
        const auto before = projectJson (d);
        for (const auto& id : {a, std::string ("nope"), std::string()})
        {
            const auto r = callExpectingError (d, "track.delete", {{"trackId", id}}, ErrorCode::trackNotFound);
            CHECK (r.error().data.at ("trackId") == id);
            CHECK (r.toJson().at ("error").at ("code") == "track_not_found");
        }
        CHECK (projectJson (d) == before);
    }
}

TEST_CASE ("T-009 AC1 track.rename changes the name in project.get", "[commands][tracks]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = createTrack (d, {{"kind", "midi"}});
    const auto b = createTrack (d, {{"kind", "audio"}});

    const auto renamed = call (d, "track.rename", {{"trackId", b}, {"name", "Vocals"}}).at ("track");
    CHECK (renamed == json ({{"id", b},
                             {"name", "Vocals"},
                             {"kind", "audio"},
                             {"clips", json::array()},
                             {"devices", json::array()},
                             {"volumeDb", 0.0},
                             {"pan", 0.0},
                             {"muted", false},
                             {"soloed", false},
                             {"monitor", "auto"}, // T-071
                             {"armed", false},
                             {"sends", json::array()},
                             {"automation", json::array()}}));
    CHECK (tracks (d).at (1) == renamed);
    CHECK (tracks (d).at (0).at ("name") == "MIDI 1"); // others untouched

    // Duplicate names are allowed.
    call (d, "track.rename", {{"trackId", a}, {"name", "Vocals"}});
    CHECK (names (tracks (d)) == std::vector<std::string>{"Vocals", "Vocals"});

    const auto before = projectJson (d);
    auto r = callExpectingError (d, "track.rename", {{"trackId", "nope"}, {"name", "X"}}, ErrorCode::trackNotFound);
    CHECK (r.error().data.at ("trackId") == "nope");
    for (const auto* bad : {"", " \t", "Track 12", "track 1"})
    {
        r = callExpectingError (d, "track.rename", {{"trackId", a}, {"name", bad}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.name");
    }
    callExpectingError (d, "track.rename", {{"trackId", a}}, ErrorCode::invalidParams);
    CHECK (projectJson (d) == before);

    // "Track" followed by something other than a number is an ordinary name.
    CHECK (call (d, "track.rename", {{"trackId", a}, {"name", "Track 1 Lead"}}).at ("track").at ("name") ==
           "Track 1 Lead");
}

TEST_CASE ("T-009 AC1 track.list returns the project.get tracks and changes nothing", "[commands][tracks]")
{
    Fixture f;
    auto& d = f.dispatcher;
    CHECK (call (d, "track.list") == json ({{"tracks", json::array()}}));

    createTrack (d, {{"kind", "midi"}, {"name", "Keys"}});
    createTrack (d, {{"kind", "audio"}, {"name", "Gtr"}});

    const auto before = projectJson (d);
    const auto listed = call (d, "track.list");
    CHECK (listed.at ("tracks") == tracks (d));
    CHECK (names (listed.at ("tracks")) == std::vector<std::string>{"Keys", "Gtr"});
    CHECK (projectJson (d) == before);
    CHECK_FALSE (d.isMutating ("track.list"));
}

TEST_CASE ("T-009 AC1 track.move reorders project.get tracks", "[commands][tracks]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = createTrack (d, {{"kind", "midi"}, {"name", "A"}});
    const auto b = createTrack (d, {{"kind", "audio"}, {"name", "B"}});
    const auto c = createTrack (d, {{"kind", "midi"}, {"name", "C"}});
    createTrack (d, {{"kind", "audio"}, {"name", "D"}});
    using Names = std::vector<std::string>;

    // Down, to the bottom, up, to the top.
    auto moved = call (d, "track.move", {{"trackId", a}, {"index", 2}});
    CHECK (names (moved.at ("tracks")) == Names{"B", "C", "A", "D"});
    CHECK (moved.at ("tracks") == tracks (d));

    call (d, "track.move", {{"trackId", b}, {"index", 3}});
    CHECK (names (tracks (d)) == Names{"C", "A", "D", "B"});

    call (d, "track.move", {{"trackId", b}, {"index", 1}});
    CHECK (names (tracks (d)) == Names{"C", "B", "A", "D"});

    call (d, "track.move", {{"trackId", a}, {"index", 0}});
    CHECK (names (tracks (d)) == Names{"A", "C", "B", "D"});
    CHECK (tracks (d).at (1).at ("id") == c); // ids and kinds travel with the track
    CHECK (tracks (d).at (1).at ("kind") == "midi");

    SECTION ("moving to the current index changes nothing and adds no undo step")
    {
        const auto before = projectJson (d);
        call (d, "track.move", {{"trackId", c}, {"index", 1}});
        CHECK (projectJson (d) == before);
        CHECK (call (d, "edit.undo").at ("description") == "track.move"); // undoes the previous real move
        CHECK (names (tracks (d)) == Names{"C", "B", "A", "D"});
    }

    SECTION ("errors change nothing")
    {
        const auto before = projectJson (d);
        auto r = callExpectingError (d, "track.move", {{"trackId", a}, {"index", 4}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.index");
        callExpectingError (d, "track.move", {{"trackId", a}, {"index", -1}}, ErrorCode::invalidParams);
        callExpectingError (d, "track.move", {{"trackId", a}}, ErrorCode::invalidParams);
        r = callExpectingError (d, "track.move", {{"trackId", "nope"}, {"index", 0}}, ErrorCode::trackNotFound);
        CHECK (r.error().data.at ("trackId") == "nope");
        CHECK (projectJson (d) == before);
    }
}

TEST_CASE ("T-009 track commands need an open project", "[commands][tracks]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher d (testEngine.engine());
    for (const auto* method : {"track.create", "track.delete", "track.rename", "track.list", "track.move"})
    {
        INFO (method);
        CHECK (d.dispatch (method, json::object()).error().code == ErrorCode::noProject);
    }
}

TEST_CASE ("T-009 AC2 track.create is undoable", "[commands][tracks][undo]")
{
    Fixture f;
    requireUndoable (f.dispatcher, "track.create", {{"kind", "midi"}});
    requireUndoable (f.dispatcher, "track.create", {{"kind", "audio"}, {"name", "Top"}, {"index", 0}});

    // Two creates, two undo steps; undo back to the empty project.
    call (f.dispatcher, "track.create", {{"kind", "audio"}});
    CHECK (tracks (f.dispatcher).size() == 3);
    call (f.dispatcher, "edit.undo");
    call (f.dispatcher, "edit.undo");
    call (f.dispatcher, "edit.undo");
    CHECK (tracks (f.dispatcher) == json::array());
}

TEST_CASE ("T-009 AC2 track.delete is undoable and restores id, position and kind", "[commands][tracks][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    createTrack (d, {{"kind", "audio"}, {"name", "A"}});
    const auto b = createTrack (d, {{"kind", "midi"}, {"name", "B"}});
    createTrack (d, {{"kind", "audio"}, {"name", "C"}});

    requireUndoable (d, "track.delete", {{"trackId", b}});

    // After the redo, undo once more and check the restored track explicitly.
    call (d, "edit.undo");
    CHECK (tracks (d).at (1) == json ({{"id", b},
                                       {"name", "B"},
                                       {"kind", "midi"},
                                       {"clips", json::array()},
                                       {"devices", json::array()},
                                       {"volumeDb", 0.0},
                                       {"pan", 0.0},
                                       {"muted", false},
                                       {"soloed", false},
                                       {"monitor", "auto"}, // T-071
                                       {"armed", false},
                                       {"sends", json::array()},
                                       {"automation", json::array()}}));
}

TEST_CASE ("T-009 AC2 track.rename is undoable", "[commands][tracks][undo]")
{
    Fixture f;
    const auto a = createTrack (f.dispatcher, {{"kind", "midi"}});
    requireUndoable (f.dispatcher, "track.rename", {{"trackId", a}, {"name", "Lead"}});
    call (f.dispatcher, "edit.undo");
    CHECK (tracks (f.dispatcher).at (0).at ("name") == "MIDI 1");
}

TEST_CASE ("T-009 AC2 track.rename to the current name changes nothing and adds no undo step",
           "[commands][tracks][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = createTrack (d, {{"kind", "midi"}, {"name", "Keys"}});
    call (d, "track.rename", {{"trackId", a}, {"name", "Lead"}});

    const auto before = projectJson (d);
    const auto renamed = call (d, "track.rename", {{"trackId", a}, {"name", "Lead"}}).at ("track");
    CHECK (renamed == json ({{"id", a},
                             {"name", "Lead"},
                             {"kind", "midi"},
                             {"clips", json::array()},
                             {"devices", json::array()},
                             {"volumeDb", 0.0},
                             {"pan", 0.0},
                             {"muted", false},
                             {"soloed", false},
                             {"monitor", "auto"}, // T-071
                             {"armed", false},
                             {"sends", json::array()},
                             {"automation", json::array()}}));
    CHECK (projectJson (d) == before);

    // The next undo reverts the previous real rename, then the create; nothing else is in between.
    CHECK (call (d, "edit.undo").at ("description") == "track.rename");
    CHECK (names (tracks (d)) == std::vector<std::string>{"Keys"});
    CHECK (call (d, "edit.undo").at ("description") == "track.create");
    CHECK (call (d, "edit.undo").at ("applied") == false);
}

TEST_CASE ("T-009 track.create beyond Tracktion's track limit fails with limit_exceeded", "[commands][tracks]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto limit = vibe::model::maxArrangementTracks (f.dispatcher.context().requireProject().edit());
    REQUIRE (limit > 0);

    for (int i = 0; i < limit; ++i)
        REQUIRE (d.dispatch ("track.create", {{"kind", i % 2 == 0 ? "midi" : "audio"}}).ok());

    const auto before = projectJson (d);
    const auto r = callExpectingError (d, "track.create", {{"kind", "midi"}}, ErrorCode::limitExceeded);
    CHECK (r.toJson().at ("error").at ("code") == "limit_exceeded");
    CHECK (r.error().data == json ({{"what", "tracks"}, {"limit", limit}}));
    CHECK (projectJson (d) == before);
    CHECK (tracks (d).size() == static_cast<std::size_t> (limit));
    CHECK (call (d, "edit.undo").at ("description") == "track.create"); // the failure left no undo step
}

TEST_CASE ("T-009 AC2 track.move is undoable", "[commands][tracks][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto a = createTrack (d, {{"kind", "midi"}, {"name", "A"}});
    createTrack (d, {{"kind", "audio"}, {"name", "B"}});
    const auto c = createTrack (d, {{"kind", "midi"}, {"name", "C"}});

    requireUndoable (d, "track.move", {{"trackId", a}, {"index", 2}}); // A B C -> B C A (down)
    requireUndoable (d, "track.move", {{"trackId", c}, {"index", 0}}); // B C A -> C B A (up)
    call (d, "edit.undo");
    call (d, "edit.undo");
    CHECK (names (tracks (d)) == std::vector<std::string>{"A", "B", "C"});
}

TEST_CASE ("T-009 AC2 track.list is a query and adds no undo step", "[commands][tracks][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    createTrack (d, {{"kind", "midi"}, {"name", "A"}});
    call (d, "track.list");
    // Undo still reverts the create, then nothing is left.
    CHECK (call (d, "edit.undo").at ("description") == "track.create");
    CHECK (call (d, "edit.undo") == json ({{"applied", false}}));
}

TEST_CASE ("T-009 track kind is stored in the track state (saved with the Edit)", "[commands][tracks]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createTrack (d, {{"kind", "midi"}});

    auto& edit = d.context().requireProject().edit();
    auto* track = vibe::model::findTrack (edit, id);
    REQUIRE (track != nullptr);
    CHECK (track->state.getProperty (vibe::model::trackKindProperty()).toString() == "midi");

    // The Edit XML carries the kind, so a saved and reloaded project keeps it.
    const auto xml = edit.state.toXmlString();
    CHECK (xml.contains ("vibeKind=\"midi\""));
}

// Regression (verification of attempt 1): over RPC, one edit.undo after track.create did not remove the
// track. Tracktion sorts the Edit's children asynchronously after a track is added (TrackList's
// AsyncUpdater); that sort was recorded as its own undo step because the project.get behind the RPC
// project.changed notification had already begun a new transaction. These tests run the same sequence and
// pump the message loop between commands like the running engine does.
TEST_CASE ("T-009 AC2 track.create is one undo step when the message loop runs between commands",
           "[commands][tracks][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    using vibe::test::pumpMessageLoop;

    // What the RPC server does after a mutating command: read project.get for project.changed.
    const auto createLikeRpc = [&d] (const json& params)
    {
        const auto id = createTrack (d, params);
        call (d, "project.get");
        pumpMessageLoop();
        return id;
    };
    const auto undoLikeRpc = [&d]
    {
        auto undo = call (d, "edit.undo");
        call (d, "project.get");
        pumpMessageLoop();
        return undo;
    };
    pumpMessageLoop();

    SECTION ("create, undo")
    {
        createLikeRpc ({{"kind", "midi"}});
        CHECK (undoLikeRpc() == json ({{"applied", true}, {"description", "track.create"}}));
        CHECK (tracks (d) == json::array());
        CHECK (call (d, "edit.undo").at ("applied") == false);
    }

    SECTION ("create twice, undo twice in reverse order, redo twice")
    {
        createLikeRpc ({{"kind", "midi"}, {"name", "One"}});
        createLikeRpc ({{"kind", "audio"}, {"name", "Two"}, {"index", 0}});
        CHECK (names (tracks (d)) == std::vector<std::string>{"Two", "One"});

        CHECK (undoLikeRpc().at ("description") == "track.create");
        CHECK (names (tracks (d)) == std::vector<std::string>{"One"});
        CHECK (undoLikeRpc().at ("description") == "track.create");
        CHECK (tracks (d) == json::array());
        CHECK (undoLikeRpc().at ("applied") == false);

        CHECK (call (d, "edit.redo").at ("description") == "track.create");
        pumpMessageLoop();
        CHECK (call (d, "edit.redo").at ("description") == "track.create");
        pumpMessageLoop();
        CHECK (names (tracks (d)) == std::vector<std::string>{"Two", "One"});
        CHECK (call (d, "edit.redo").at ("applied") == false);
    }
}

// Review (re-review minor): Tracktion's UndoTransactionTimer begins a new (empty) transaction ~350 ms after
// a change. The dispatcher's debug tripwire for undo actions recorded between commands must not mistake
// that for an asynchronous change (it aborts the test binary if it fires).
TEST_CASE ("T-009 idling longer than Tracktion's undo transaction timer between commands is not a stray change",
           "[commands][tracks][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    using vibe::test::pumpMessageLoop;
    pumpMessageLoop(); // lets the Edit register its UndoTransactionTimer listener

    const auto first = createTrack (d, {{"kind", "midi"}, {"name", "One"}});
    pumpMessageLoop (500);
    call (d, "track.rename", {{"trackId", first}, {"name", "Renamed"}});
    pumpMessageLoop (500);
    createTrack (d, {{"kind", "audio"}, {"name", "Two"}, {"index", 0}});
    pumpMessageLoop (500);
    CHECK (names (tracks (d)) == std::vector<std::string>{"Two", "Renamed"});
    pumpMessageLoop (500);

    CHECK (call (d, "edit.undo").at ("description") == "track.create");
    pumpMessageLoop (500);
    CHECK (call (d, "edit.undo").at ("description") == "track.rename");
    pumpMessageLoop (500);
    CHECK (call (d, "edit.redo").at ("description") == "track.rename");
    pumpMessageLoop (500);
    CHECK (names (tracks (d)) == std::vector<std::string>{"Renamed"});
    CHECK (call (d, "edit.undo").at ("description") == "track.rename");
    CHECK (call (d, "edit.undo").at ("description") == "track.create");
    CHECK (call (d, "edit.undo").at ("applied") == false);
}

// Review: the dispatcher's settlePendingChanges() must re-sort an out-of-order track synchronously, inside
// the command's own undo step. The test command puts a track at child 0 of EDIT (before the Edit's
// non-track state), which Tracktion's deferred sort would otherwise fix as a separate undo step.
TEST_CASE ("T-009 settle re-sorts an out-of-order track inside the command's undo step", "[commands][tracks][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    using vibe::test::pumpMessageLoop;
    pumpMessageLoop();

    auto& edit = d.context().project()->edit();
    REQUIRE (d.registerCustomCommand (vibe::commands::CommandSpec{"test.addTrackOutOfOrder", true},
                                      [] (vibe::commands::CommandContext& context, const json&)
                                      {
                                          auto& e = context.requireProject().edit();
                                          auto track = e.insertNewAudioTrack (
                                              tracktion::TrackInsertPoint (nullptr, nullptr), nullptr, false);
                                          if (track == nullptr)
                                              throw std::runtime_error ("insertNewAudioTrack failed");
                                          e.state.moveChild (e.state.indexOf (track->state), 0, &e.getUndoManager());
                                          return json{{"indexAfterHandler", e.state.indexOf (track->state)}};
                                      }));

    const auto childOrder = [&edit]
    {
        std::vector<std::string> types;
        for (const auto& child : edit.state)
            types.push_back (child.getType().toString().toStdString());
        return types;
    };
    const auto before = childOrder();
    const auto& undoManager = d.context().project()->undoManager();
    const auto undoStepsBefore = undoManager.getUndoDescriptions().size();

    CHECK (call (d, "test.addTrackOutOfOrder").at ("indexAfterHandler") == 0);

    // Sorted synchronously: the movable track is now the last child, after all non-track state.
    const auto audioTracks = tracktion::getAudioTracks (edit);
    REQUIRE (audioTracks.size() == 1);
    CHECK (edit.state.indexOf (audioTracks.getFirst()->state) == edit.state.getNumChildren() - 1);
    CHECK (undoManager.getUndoDescriptions().size() == undoStepsBefore + 1);
    CHECK (undoManager.getUndoDescriptions().strings.getLast() == "test.addTrackOutOfOrder");

    // The deferred sort finds nothing to do: no extra undo step appears while the loop runs.
    pumpMessageLoop (500);
    CHECK (undoManager.getUndoDescriptions().size() == undoStepsBefore + 1);

    // One undo removes the track and restores the Edit's child order exactly.
    CHECK (call (d, "edit.undo").at ("description") == "test.addTrackOutOfOrder");
    CHECK (tracktion::getAudioTracks (edit).isEmpty());
    CHECK (childOrder() == before);
    CHECK (call (d, "edit.undo").at ("applied") == false);
}
