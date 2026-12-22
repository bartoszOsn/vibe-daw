// T-102: live breakpoint gestures (`gesture {id, phase}` on automation.setPoints, ADR-087 extended).
// AC2: a completed breakpoint drag leaves exactly one undo step restoring the pre-gesture points; an abandoned
//      gesture is closed with at most one step.
// Also: every call changes the points (and what plays) at once, the fader created for a track's first volume points
// covers the gesture, undo steps recorded before the gesture still work after its undo, switched-off automation
// stays off, a gesture id cannot switch targets, an ordinary undo step recorded while a gesture is open (an agent's
// edit of the same lane, another connection's gesture, a tempo change) splits the gesture and keeps undo/redo exact.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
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

json point (double beat, double value)
{
    return json{{"beat", beat}, {"value", value}, {"curve", 0}};
}

/** A project with a MIDI track playing a held chord on the built-in synth, its volume automated 0 -> 8 beats. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;

    Fixture()
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        call (dispatcher, "device.addInstrument", {{"trackId", track}, {"pluginId", "synth"}});
        const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 16}})
                              .at ("clip")
                              .at ("id")
                              .get<std::string>();
        call (dispatcher, "notes.add",
              {{"clipId", clip},
               {"notes", json::array ({json{{"pitch", 60}, {"start", 0}, {"length", 16}, {"velocity", 110}}})}});
        call (dispatcher, "automation.setPoints",
              {{"trackId", track}, {"target", "volume"}, {"points", json::array ({point (0, -20), point (8, -6)})}});
        pumpMessageLoop();
    }

    json lane (const std::string& trackId, const std::string& target = "volume")
    {
        return call (dispatcher, "automation.get", {{"trackId", trackId}, {"target", target}}).at ("lane");
    }

    json points (const std::string& trackId, const std::string& target = "volume")
    {
        return lane (trackId, target).at ("points");
    }

    /** One automation.setPoints call of gesture `id` rewriting start..end with `newPoints`. */
    json gestureCall (const std::string& id, const std::string& phase, double start, double end, const json& newPoints,
                      const std::string& trackId = {}, const std::string& target = "volume")
    {
        const auto result = call (dispatcher, "automation.setPoints",
                                  {{"trackId", trackId.empty() ? track : trackId},
                                   {"target", target},
                                   {"points", newPoints},
                                   {"start", start},
                                   {"end", end},
                                   {"gesture", {{"id", id}, {"phase", phase}}}});
        pumpMessageLoop (5);
        return result.at ("lane").at ("points");
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    std::string undoDescription()
    {
        return call (dispatcher, "edit.getHistory").value ("undoDescription", std::string());
    }

    void undo()
    {
        call (dispatcher, "edit.undo");
        pumpMessageLoop (5);
    }

    void redo()
    {
        call (dispatcher, "edit.redo");
        pumpMessageLoop (5);
    }

    /** Integrated loudness of the track alone over beats 0..8 (what playback of the current points sounds like). */
    double loudness()
    {
        return call (dispatcher, "analysis.analyze",
                     {{"target", "tracks"}, {"trackIds", json::array ({track})}, {"start", 0}, {"end", 8}})
            .at ("levels")
            .at ("integratedLufs")
            .get<double>();
    }
};

const json original = json::array ({point (0, -20), point (8, -6)});

/** What undo/redo must restore: the volume lane's points and the tempo. */
struct State
{
    json points;
    double tempo = 0;
};

bool samePoints (const json& a, const json& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        for (const auto* key : {"beat", "value", "curve"})
            if (std::abs (a[i].at (key).get<double>() - b[i].at (key).get<double>()) > 1e-6)
                return false;
    return true;
}

State stateOf (Fixture& f)
{
    return {f.points (f.track), call (f.dispatcher, "transport.get").at ("tempoBpm").get<double>()};
}

void checkState (Fixture& f, const State& expected, const std::string& when)
{
    const auto now = stateOf (f);
    INFO (when << ": points " << now.points.dump() << " at " << now.tempo << " BPM, expected " << expected.points.dump()
               << " at " << expected.tempo << " BPM");
    CHECK (samePoints (now.points, expected.points));
    CHECK (std::abs (now.tempo - expected.tempo) < 1e-9);
}

/** `states` are the states before and after each of the last states.size() - 1 undo steps (the last one is now):
    undoes all of them, checking every state on the way, then redoes all of them the same way. */
void checkHistory (Fixture& f, const std::vector<State>& states)
{
    const auto steps = static_cast<int> (states.size()) - 1;
    checkState (f, states.back(), "now");
    for (int i = steps - 1; i >= 0; --i)
    {
        f.undo();
        checkState (f, states[static_cast<std::size_t> (i)], "after undo to state " + std::to_string (i));
    }
    for (int i = 1; i <= steps; ++i)
    {
        f.redo();
        checkState (f, states[static_cast<std::size_t> (i)], "after redo to state " + std::to_string (i));
    }
}
} // namespace

TEST_CASE ("T-102 AC2 a completed breakpoint drag leaves exactly one undo step restoring the pre-gesture points",
           "[commands][gestures][automation][undo]")
{
    Fixture f;
    REQUIRE (f.points (f.track) == original);
    const auto steps = f.undoSteps();

    SECTION ("moving a point: every call changes the points at once, \"end\" records one step")
    {
        // The drag moves the point at beat 8 to beat 6 and on to beat 4; each call rewrites the whole range the
        // gesture touched so far (4..8), as the UI does.
        CHECK (f.gestureCall ("drag", "begin", 6, 8, json::array ({point (6, -3)})) ==
               json::array ({point (0, -20), point (6, -3)}));
        CHECK (f.undoSteps() == steps);
        CHECK (f.points (f.track) == json::array ({point (0, -20), point (6, -3)}));
        CHECK (f.gestureCall ("drag", "update", 4, 8, json::array ({point (4, -10)})) ==
               json::array ({point (0, -20), point (4, -10)}));
        CHECK (f.undoSteps() == steps);

        const auto final = json::array ({point (0, -20), point (5, -12)});
        CHECK (f.gestureCall ("drag", "end", 4, 8, json::array ({point (5, -12)})) == final);
        CHECK (f.undoSteps() == steps + 1);
        CHECK (f.undoDescription() == "automation.setPoints");

        f.undo();
        CHECK (f.points (f.track) == original);
        CHECK (f.undoSteps() == steps);
        f.redo();
        CHECK (f.points (f.track) == final);
        f.undo();
        CHECK (f.points (f.track) == original);
    }

    SECTION ("adding a point while pressed (more points than before), then undo/redo")
    {
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        CHECK (f.points (f.track) == json::array ({point (0, -20), point (2, -30), point (8, -6)}));
        f.gestureCall ("add", "update", 2, 3, json::array ({point (3, -40)}));
        const auto final = json::array ({point (0, -20), point (3, -40), point (8, -6)});
        CHECK (f.gestureCall ("add", "end", 2, 3, json::array ({point (3, -40)})) == final);
        CHECK (f.undoSteps() == steps + 1);
        f.undo();
        CHECK (f.points (f.track) == original);
        f.redo();
        CHECK (f.points (f.track) == final);
    }

    SECTION ("a gesture that ends where it started adds no undo step")
    {
        f.gestureCall ("back", "begin", 6, 8, json::array ({point (6, -3)}));
        f.gestureCall ("back", "end", 6, 8, json::array ({point (8, -6)}));
        CHECK (f.points (f.track) == original);
        CHECK (f.undoSteps() == steps);
    }

    SECTION ("live points are what plays: a render during the gesture follows them")
    {
        const auto before = f.loudness();
        f.gestureCall ("quiet", "begin", 0, 8, json::array ({point (0, -60), point (8, -60)}));
        const auto during = f.loudness();
        INFO ("loudness before " << before << " LUFS, during the gesture " << during << " LUFS");
        CHECK (during < before - 25);
        f.gestureCall ("quiet", "end", 0, 8, json::array ({point (0, -60), point (8, -60)}));
        f.undo();
        CHECK (std::abs (f.loudness() - before) < 0.01);
    }

    SECTION ("the first volume points of a track without a fader: the fader's creation is the gesture's one step")
    {
        const auto audio =
            call (f.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        const auto before = f.undoSteps();
        f.gestureCall ("new", "begin", 4, 4, json::array ({point (4, -12)}), audio);
        CHECK (f.undoSteps() <= before + 1); // at most the fader's creation
        f.gestureCall ("new", "update", 4, 6, json::array ({point (6, -18)}), audio);
        f.gestureCall ("new", "end", 4, 6, json::array ({point (6, -24)}), audio);
        CHECK (f.undoSteps() == before + 1);
        CHECK (f.points (audio) == json::array ({point (6, -24)}));
        f.undo();
        CHECK (f.points (audio) == json::array());
        CHECK (f.undoSteps() == before);
        f.redo();
        CHECK (f.points (audio) == json::array ({point (6, -24)}));
    }

    SECTION ("undo steps recorded before the gesture still work after its undo")
    {
        // Two ordinary steps, then a gesture that moves, adds and removes points.
        call (f.dispatcher, "automation.setPoints",
              {{"trackId", f.track}, {"target", "volume"}, {"points", json::array ({point (12, 0)})}});
        const auto threePoints = json::array ({point (0, -20), point (8, -6), point (12, 0)});
        REQUIRE (f.points (f.track) == threePoints);
        call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 100}});
        const auto withTempo = f.points (f.track);
        CHECK (withTempo == threePoints); // beats kept (remapOnTempoChange)

        f.gestureCall ("mix", "begin", 0, 12,
                       json::array ({point (1, -1), point (2, -2), point (3, -3), point (4, -4)}));
        f.gestureCall ("mix", "end", 0, 12, json::array ({point (5, -5)}));
        CHECK (f.points (f.track) == json::array ({point (5, -5)}));
        f.undo();
        CHECK (f.points (f.track) == threePoints);
        f.undo(); // the tempo change
        CHECK (f.points (f.track) == threePoints);
        f.undo(); // the point at beat 12
        CHECK (f.points (f.track) == original);
        f.undo(); // the fixture's points
        CHECK (f.points (f.track) == json::array());
        f.redo();
        f.redo();
        f.redo();
        CHECK (f.points (f.track) == threePoints);
        f.redo();
        CHECK (f.points (f.track) == json::array ({point (5, -5)}));
    }

    SECTION ("switched-off automation stays off through the gesture and its undo")
    {
        call (f.dispatcher, "automation.setEnabled", {{"trackId", f.track}, {"target", "volume"}, {"enabled", false}});
        const auto stepsOff = f.undoSteps();
        f.gestureCall ("off", "begin", 6, 8, json::array ({point (6, -3)}));
        f.gestureCall ("off", "end", 6, 8, json::array ({point (7, -3)}));
        CHECK (f.lane (f.track).at ("enabled") == false);
        CHECK (f.undoSteps() == stepsOff + 1);
        f.undo();
        CHECK (f.points (f.track) == original);
        CHECK (f.lane (f.track).at ("enabled") == false);
        f.undo();
        CHECK (f.lane (f.track).at ("enabled") == true);
    }

    SECTION ("clearing every point live and undoing brings the points back")
    {
        f.gestureCall ("clear", "begin", 0, 8, json::array());
        CHECK (f.points (f.track) == json::array());
        f.gestureCall ("clear", "end", 0, 8, json::array());
        CHECK (f.undoSteps() == steps + 1);
        f.undo();
        CHECK (f.points (f.track) == original);
        f.redo();
        CHECK (f.points (f.track) == json::array());
    }

    SECTION ("master volume and a device parameter")
    {
        f.gestureCall ("m", "begin", 0, 0, json::array ({point (0, -3)}), "master");
        f.gestureCall ("m", "end", 0, 4, json::array ({point (4, -9)}), "master");
        CHECK (f.points ("master") == json::array ({point (4, -9)}));
        CHECK (f.undoSteps() == steps + 1);
        f.undo();
        CHECK (f.points ("master") == json::array());

        const auto device = f.points (f.track); // keep the volume lane unchanged
        const auto targets = call (f.dispatcher, "automation.listTargets", {{"trackId", f.track}}).at ("targets");
        std::string level;
        for (const auto& target : targets)
            if (target.value ("kind", std::string()) == "deviceParameter" &&
                target.value ("parameterId", std::string()) == "level")
                level = target.at ("target").get<std::string>();
        REQUIRE_FALSE (level.empty());
        f.gestureCall ("p", "begin", 2, 2, json::array ({point (2, 0.25)}), f.track, level);
        f.gestureCall ("p", "end", 2, 2, json::array ({point (2, 0.5)}), f.track, level);
        CHECK (f.points (f.track, level) == json::array ({point (2, 0.5)}));
        f.undo();
        CHECK (f.points (f.track, level) == json::array());
        CHECK (f.points (f.track) == device);
    }
}

TEST_CASE ("T-102 AC2 an abandoned breakpoint gesture is closed with at most one undo step",
           "[commands][gestures][automation][undo]")
{
    Fixture f;
    auto& context = f.dispatcher.context();
    const auto steps = f.undoSteps();

    SECTION ("client disconnect")
    {
        context.setCaller (7);
        f.gestureCall ("drag", "begin", 6, 8, json::array ({point (6, -3)}));
        f.gestureCall ("drag", "update", 5, 8, json::array ({point (5, -4)}));
        context.setCaller (0);
        CHECK (f.undoSteps() == steps);

        const auto closed = f.dispatcher.closeGesturesOf (7);
        CHECK (closed == std::vector<std::string>{"automation.setPoints"});
        CHECK (f.undoSteps() == steps + 1);
        CHECK (context.gestures().size() == 0);
        CHECK (f.points (f.track) == json::array ({point (0, -20), point (5, -4)}));
        f.undo();
        CHECK (f.points (f.track) == original);
        CHECK (f.dispatcher.closeGesturesOf (7).empty());
    }

    SECTION ("idle timeout")
    {
        f.gestureCall ("drag", "begin", 6, 8, json::array ({point (6, -3)}));
        const auto now = std::chrono::steady_clock::now();
        CHECK (f.dispatcher.closeIdleGestures (now, std::chrono::hours (1)).empty());
        const auto closed = f.dispatcher.closeIdleGestures (now + vibe::commands::gestureIdleTimeout);
        CHECK (closed.size() == 1);
        CHECK (f.undoSteps() == steps + 1);
        f.undo();
        CHECK (f.points (f.track) == original);
    }

    SECTION ("a closed gesture that changed nothing leaves no undo step")
    {
        context.setCaller (7);
        f.gestureCall ("drag", "begin", 6, 8, json::array ({point (6, -3)}));
        f.gestureCall ("drag", "update", 6, 8, json::array ({point (8, -6)}));
        context.setCaller (0);
        CHECK (f.dispatcher.closeGesturesOf (7).empty());
        CHECK (f.undoSteps() == steps);
        CHECK (f.points (f.track) == original);
    }

    SECTION ("a gesture whose track is deleted meanwhile records nothing")
    {
        f.gestureCall ("gone", "begin", 6, 8, json::array ({point (6, -3)}));
        call (f.dispatcher, "track.delete", {{"trackId", f.track}});
        const auto afterDelete = f.undoSteps();
        CHECK (f.dispatcher.closeGesturesOf (0).empty());
        CHECK (f.undoSteps() == afterDelete);
        CHECK (context.gestures().size() == 0);
    }
}

TEST_CASE ("T-102 breakpoint gesture params are checked", "[commands][gestures][automation]")
{
    Fixture f;

    SECTION ("an open gesture id cannot switch to another target")
    {
        f.gestureCall ("g", "begin", 6, 8, json::array ({point (6, -3)}));
        const auto refused =
            f.dispatcher.dispatch ("automation.setPoints", {{"trackId", f.track},
                                                            {"target", "pan"},
                                                            {"points", json::array ({point (1, 0.5)})},
                                                            {"gesture", {{"id", "g"}, {"phase", "update"}}}});
        REQUIRE_FALSE (refused.ok());
        CHECK (refused.error().code == ErrorCode::invalidParams);
    }

    SECTION ("an invalid value fails and keeps the gesture open")
    {
        f.gestureCall ("g", "begin", 6, 8, json::array ({point (6, -3)}));
        const auto refused =
            f.dispatcher.dispatch ("automation.setPoints", {{"trackId", f.track},
                                                            {"target", "volume"},
                                                            {"points", json::array ({point (6, 20)})},
                                                            {"gesture", {{"id", "g"}, {"phase", "update"}}}});
        REQUIRE_FALSE (refused.ok());
        CHECK (refused.error().code == ErrorCode::invalidParams);
        CHECK (f.dispatcher.context().gestures().size() == 1);
        f.gestureCall ("g", "end", 6, 8, json::array ({point (7, -3)}));
        CHECK (f.dispatcher.context().gestures().size() == 0);
    }

    SECTION ("gestures cannot be batched")
    {
        const auto refused = f.dispatcher.dispatch (
            "edit.batch", {{"commands", json::array ({json{{"method", "automation.setPoints"},
                                                           {"params",
                                                            {{"trackId", f.track},
                                                             {"target", "volume"},
                                                             {"points", json::array ({point (1, -3)})},
                                                             {"gesture", {{"id", "b"}, {"phase", "begin"}}}}}}})}});
        REQUIRE_FALSE (refused.ok());
        CHECK (refused.error().code == ErrorCode::invalidParams);
    }
}

// Review finding 1: an ordinary undoable write to the lane while a gesture is open.
TEST_CASE ("T-102 an ordinary edit of the lane during a breakpoint gesture keeps every undo and redo state exact",
           "[commands][gestures][automation][undo]")
{
    Fixture f;
    auto& context = f.dispatcher.context();
    const auto tempo = stateOf (f).tempo;
    const auto steps = f.undoSteps();
    const State before{original, tempo};
    const State added{json::array ({point (0, -20), point (2, -30), point (8, -6)}), tempo};

    SECTION ("automation.setPoints without a gesture (the reviewer's sequence)")
    {
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        call (f.dispatcher, "automation.setPoints",
              {{"trackId", f.track},
               {"target", "volume"},
               {"points", json::array ({point (0, -1)})},
               {"start", 0},
               {"end", 100}});
        CHECK (f.undoSteps() == steps + 2); // the gesture so far, then the edit
        f.gestureCall ("add", "end", 2, 3, json::array ({point (3, -40)}));
        CHECK (f.undoSteps() == steps + 3);
        CHECK (context.gestures().size() == 0);
        checkHistory (f, {before,
                          added,
                          {json::array ({point (0, -1)}), tempo},
                          {json::array ({point (0, -1), point (3, -40)}), tempo}});
    }

    SECTION ("automation.removePoints")
    {
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        call (f.dispatcher, "automation.removePoints",
              {{"trackId", f.track}, {"target", "volume"}, {"start", 0}, {"end", 1}});
        f.gestureCall ("add", "end", 2, 3, json::array ({point (3, -40)}));
        CHECK (f.undoSteps() == steps + 3);
        checkHistory (f, {before,
                          added,
                          {json::array ({point (2, -30), point (8, -6)}), tempo},
                          {json::array ({point (3, -40), point (8, -6)}), tempo}});
    }

    SECTION ("two connections each drag a point of the lane")
    {
        context.setCaller (7);
        f.gestureCall ("a", "begin", 2, 2, json::array ({point (2, -30)}));
        context.setCaller (8);
        f.gestureCall ("b", "begin", 6, 8, json::array ({point (6, -3)}));
        context.setCaller (7);
        // Ending "a" splits the open "b": both steps so far are one step, then the rest of "a".
        f.gestureCall ("a", "end", 2, 3, json::array ({point (3, -40)}));
        CHECK (f.undoSteps() == steps + 2);
        context.setCaller (8);
        f.gestureCall ("b", "end", 5, 8, json::array ({point (5, -3)}));
        context.setCaller (0);
        CHECK (f.undoSteps() == steps + 3);
        CHECK (context.gestures().size() == 0);
        checkHistory (f, {before,
                          {json::array ({point (0, -20), point (2, -30), point (6, -3)}), tempo},
                          {json::array ({point (0, -20), point (3, -40), point (6, -3)}), tempo},
                          {json::array ({point (0, -20), point (3, -40), point (5, -3)}), tempo}});
    }

    SECTION ("the engine closes one connection's gesture while another one's is open on the lane")
    {
        context.setCaller (7);
        f.gestureCall ("a", "begin", 2, 2, json::array ({point (2, -30)}));
        context.setCaller (8);
        f.gestureCall ("b", "begin", 6, 8, json::array ({point (6, -3)}));
        context.setCaller (0);
        CHECK (f.dispatcher.closeGesturesOf (7) == std::vector<std::string>{"automation.setPoints"});
        CHECK (f.undoSteps() == steps + 1);
        context.setCaller (8);
        f.gestureCall ("b", "end", 5, 8, json::array ({point (5, -3)}));
        context.setCaller (0);
        CHECK (f.undoSteps() == steps + 2);
        checkHistory (f, {before,
                          {json::array ({point (0, -20), point (2, -30), point (6, -3)}), tempo},
                          {json::array ({point (0, -20), point (2, -30), point (5, -3)}), tempo}});
    }

    SECTION ("a gesture split by an edit and then closed by the engine without another call adds nothing more")
    {
        context.setCaller (7);
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        context.setCaller (0);
        call (f.dispatcher, "automation.removePoints",
              {{"trackId", f.track}, {"target", "volume"}, {"start", 0}, {"end", 1}});
        CHECK (f.undoSteps() == steps + 2);
        CHECK (f.dispatcher.closeGesturesOf (7).empty());
        CHECK (f.undoSteps() == steps + 2);
        checkHistory (f, {before, added, {json::array ({point (2, -30), point (8, -6)}), tempo}});
    }

    SECTION ("reads during the gesture split nothing: still one step")
    {
        f.gestureCall ("drag", "begin", 6, 8, json::array ({point (6, -3)}));
        static_cast<void> (stateOf (f));
        call (f.dispatcher, "edit.getHistory");
        f.gestureCall ("drag", "end", 5, 8, json::array ({point (5, -3)}));
        CHECK (f.undoSteps() == steps + 1);
        checkHistory (f, {before, {json::array ({point (0, -20), point (5, -3)}), tempo}});
    }
}

// Review finding 2: a tempo change (an ordinary step that remaps every curve) while a gesture is open.
TEST_CASE ("T-102 a tempo change during a breakpoint gesture keeps every undo and redo state exact",
           "[commands][gestures][automation][undo]")
{
    Fixture f;
    const auto tempo = stateOf (f).tempo;
    REQUIRE (std::abs (tempo - 60) > 1);
    const auto steps = f.undoSteps();

    SECTION ("transport.setTempo (the reviewer's sequence)")
    {
        f.gestureCall ("drag", "begin", 6, 8, json::array ({point (6, -3)}));
        call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 60}});
        pumpMessageLoop (5);
        f.gestureCall ("drag", "end", 5, 8, json::array ({point (5, -3)}));
        CHECK (f.undoSteps() == steps + 3);
        const auto moved = json::array ({point (0, -20), point (6, -3)});
        checkHistory (
            f, {{original, tempo}, {moved, tempo}, {moved, 60}, {json::array ({point (0, -20), point (5, -3)}), 60}});
    }

    SECTION ("transport.setTimeSignature")
    {
        f.gestureCall ("drag", "begin", 6, 8, json::array ({point (6, -3)}));
        call (f.dispatcher, "transport.setTimeSignature", {{"numerator", 3}, {"denominator", 4}});
        pumpMessageLoop (5);
        f.gestureCall ("drag", "end", 5, 8, json::array ({point (5, -3)}));
        CHECK (f.undoSteps() == steps + 3);
        const auto moved = json::array ({point (0, -20), point (6, -3)});
        checkHistory (f, {{original, tempo},
                          {moved, tempo},
                          {moved, tempo},
                          {json::array ({point (0, -20), point (5, -3)}), tempo}});
    }
}

// Re-review finding R1: edit.undo / edit.redo (not undoable themselves) while a breakpoint gesture has live changes.
// They split the gesture first, so edit.undo undoes the gesture's change so far and the gesture restarts from the
// restored lane; edit.redo finds the redo history dropped by that step.
TEST_CASE ("T-102 edit.undo and edit.redo during a breakpoint gesture keep every undo and redo state exact",
           "[commands][gestures][automation][undo]")
{
    Fixture f;
    auto& context = f.dispatcher.context();
    const auto tempo = stateOf (f).tempo;
    const State before{original, tempo};
    const State withFour{json::array ({point (0, -20), point (4, -10), point (8, -6)}), tempo};
    const State addedOnFour{json::array ({point (0, -20), point (2, -30), point (4, -10), point (8, -6)}), tempo};
    const State endedOnFour{json::array ({point (0, -20), point (3, -40), point (4, -10), point (8, -6)}), tempo};

    SECTION ("edit.undo while the gesture has live changes (the reviewer's sequence)")
    {
        call (f.dispatcher, "automation.setPoints",
              {{"trackId", f.track}, {"target", "volume"}, {"points", json::array ({point (4, -10)})}});
        const auto steps = f.undoSteps();
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        checkState (f, addedOnFour, "during the gesture");

        // Undoes the gesture's change so far (a step of its own), not the setPoints before it.
        const auto undone = call (f.dispatcher, "edit.undo");
        pumpMessageLoop (5);
        CHECK (undone.at ("applied") == true);
        CHECK (undone.value ("description", std::string()) == "automation.setPoints");
        checkState (f, withFour, "after edit.undo during the gesture");
        CHECK (f.undoSteps() == steps);
        CHECK (context.gestures().size() == 1);

        // The gesture goes on from the restored lane (each call rewrites the whole range it has touched).
        f.gestureCall ("add", "update", 2, 2, json::array ({point (2, -35)}));
        checkState (f, {json::array ({point (0, -20), point (2, -35), point (4, -10), point (8, -6)}), tempo},
                    "after an update following edit.undo");
        f.gestureCall ("add", "end", 2, 3, json::array ({point (3, -40)}));
        CHECK (context.gestures().size() == 0);
        CHECK (f.undoSteps() == steps + 1);
        CHECK (call (f.dispatcher, "edit.getHistory").at ("canRedo") == false); // the restarted gesture's step
        checkHistory (f, {before, withFour, endedOnFour});
    }

    SECTION ("edit.undo and then edit.redo before the gesture's next call")
    {
        call (f.dispatcher, "automation.setPoints",
              {{"trackId", f.track}, {"target", "volume"}, {"points", json::array ({point (4, -10)})}});
        const auto steps = f.undoSteps();
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        f.undo();
        checkState (f, withFour, "after edit.undo during the gesture");
        // Nothing live since the undo: redo brings the gesture's change so far back.
        CHECK (call (f.dispatcher, "edit.redo").at ("applied") == true);
        pumpMessageLoop (5);
        checkState (f, addedOnFour, "after edit.redo during the gesture");
        CHECK (f.undoSteps() == steps + 1);
        f.gestureCall ("add", "end", 2, 3, json::array ({point (3, -40)}));
        CHECK (f.undoSteps() == steps + 2);
        checkHistory (f, {before, withFour, addedOnFour, endedOnFour});
    }

    SECTION ("edit.undo repeated while the gesture is open undoes earlier steps after the gesture's own")
    {
        call (f.dispatcher, "automation.setPoints",
              {{"trackId", f.track}, {"target", "volume"}, {"points", json::array ({point (4, -10)})}});
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        f.undo(); // the gesture so far
        f.undo(); // the setPoints before it: the gesture has made no live change since its split
        checkState (f, before, "after two undos during the gesture");
        f.gestureCall ("add", "end", 2, 3, json::array ({point (3, -40)}));
        checkHistory (f, {before, {json::array ({point (0, -20), point (3, -40), point (8, -6)}), tempo}});
    }

    SECTION ("edit.redo while the gesture has live changes: the gesture's step drops the redo history")
    {
        call (f.dispatcher, "automation.setPoints",
              {{"trackId", f.track}, {"target", "volume"}, {"points", json::array ({point (4, -10)})}});
        f.undo();
        const auto steps = f.undoSteps();
        f.gestureCall ("add", "begin", 2, 2, json::array ({point (2, -30)}));
        const auto redone = call (f.dispatcher, "edit.redo");
        pumpMessageLoop (5);
        CHECK (redone.at ("applied") == false);
        const State added{json::array ({point (0, -20), point (2, -30), point (8, -6)}), tempo};
        checkState (f, added, "after edit.redo during the gesture");
        CHECK (f.undoSteps() == steps + 1);
        f.gestureCall ("add", "end", 2, 3, json::array ({point (3, -40)}));
        CHECK (f.undoSteps() == steps + 2);
        checkHistory (f, {before, added, {json::array ({point (0, -20), point (3, -40), point (8, -6)}), tempo}});
    }
}
