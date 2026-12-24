// T-124: mixer.adjust.
// AC2: a gesture over 3 tracks changes all of them live, keeps their dB differences also after touching a limit and
//      coming back, and is one undo step.
// Also: groups, returns and the master; interleaved edits, undo, disconnect and idle time-out (ADR-087, ADR-115).

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
using Values = std::vector<double>;

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::vector<std::string> ids; ///< a track in a group, the group, a return track

    Fixture()
    {
        run ("project.new");
        ids.push_back (run ("track.create", {{"kind", "audio"}}).at ("track").at ("id"));
        ids.push_back (run ("track.group", {{"trackIds", {ids[0]}}}).at ("group").at ("id"));
        ids.push_back (run ("track.create", {{"kind", "return"}}).at ("track").at ("id"));
        const Values volumes{0, -6, -20};
        for (std::size_t i = 0; i < ids.size(); ++i)
            run ("mixer.setVolume", {{"trackId", ids[i]}, {"volumeDb", volumes[i]}});
        run ("mixer.setPan", {{"trackId", ids[1]}, {"pan", 0.5}});
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        pumpMessageLoop (5);
        return result.value();
    }

    json channel (const std::string& id)
    {
        const auto project = run ("project.get");
        if (id == "master")
            return project.at ("master");
        for (const auto& track : project.at ("tracks"))
            if (track.at ("id") == id)
                return track;
        FAIL ("no track " << id);
        return {};
    }

    Values read (const std::string& property, const std::vector<std::string>& of)
    {
        Values result;
        for (const auto& id : of)
            result.push_back (channel (id).at (property));
        return result;
    }
    Values volumes() { return read ("volumeDb", ids); }

    /** One call of gesture "g" that shifts the volumes. */
    void drag (double deltaDb, const std::string& phase)
    {
        run ("mixer.adjust",
             {{"trackIds", ids}, {"volumeDeltaDb", deltaDb}, {"gesture", {{"id", "g"}, {"phase", phase}}}});
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }
};

bool near (const Values& a, const Values& b)
{
    bool result = a.size() == b.size();
    for (std::size_t i = 0; result && i < a.size(); ++i)
        result = std::abs (a[i] - b[i]) < 1.0e-3;
    return result;
}

const Values start{0, -6, -20};
} // namespace

TEST_CASE ("T-124 AC2 a mixer.adjust gesture over 3 tracks is live, keeps their distances over a limit, one undo step",
           "[mixer][gestures][undo]")
{
    Fixture f;
    const auto steps = f.undoSteps();
    f.drag (3, "begin");
    CHECK (near (f.volumes(), {3, -3, -17}));
    f.drag (10, "update"); // two of them at the upper limit
    CHECK (near (f.volumes(), {6, 4, -10}));
    f.drag (15, "update");
    CHECK (near (f.volumes(), {6, 6, -5}));
    f.drag (-90, "update"); // one at the lower limit
    CHECK (near (f.volumes(), {-90, -96, -100}));
    f.drag (-2, "update");
    CHECK (near (f.volumes(), {-2, -8, -22}));
    CHECK (f.undoSteps() == steps);
    f.drag (-3, "end");
    CHECK (near (f.volumes(), {-3, -9, -23}));
    CHECK (f.undoSteps() == steps + 1);

    f.run ("edit.undo");
    CHECK (near (f.volumes(), start));
    CHECK (f.undoSteps() == steps);
    f.run ("edit.redo");
    CHECK (near (f.volumes(), {-3, -9, -23}));

    // Back where it started: nothing to undo.
    f.drag (5, "begin");
    f.drag (0, "end");
    CHECK (near (f.volumes(), {-3, -9, -23}));
    CHECK (f.undoSteps() == steps + 1);
}

TEST_CASE ("T-124 mixer.adjust without a gesture", "[mixer][undo]")
{
    Fixture f;
    const auto steps = f.undoSteps();
    const std::vector<std::string> all{"master", f.ids[1], f.ids[0]};
    const auto result =
        f.run ("mixer.adjust",
               {{"trackIds", {"master", f.ids[1], f.ids[0], "master"}}, {"volumeDeltaDb", -3}, {"panDelta", 0.75}});
    CHECK (near (f.read ("volumeDb", all), {-3, -9, -3}));
    CHECK (near (f.read ("pan", all), {0.75, 1, 0.75}));
    REQUIRE (result.at ("levels").size() == 3);
    for (std::size_t i = 0; i < all.size(); ++i)
    {
        CHECK (result.at ("levels").at (i).at ("trackId") == all[i]);
        CHECK (result.at ("levels").at (i).at ("pan") == f.channel (all[i]).at ("pan"));
        CHECK (result.at ("levels").at (i).at ("volumeDb") == f.channel (all[i]).at ("volumeDb"));
    }
    CHECK (f.undoSteps() == steps + 1);
    f.run ("mixer.adjust", {{"trackIds", all}, {"volumeDeltaDb", 0}});
    CHECK (f.undoSteps() == steps + 1);
    f.run ("edit.undo");
    CHECK (near (f.read ("volumeDb", all), {0, -6, 0}));
    CHECK (near (f.read ("pan", all), {0, 0.5, 0}));
}

TEST_CASE ("T-124 a mixer.adjust gesture that gives the master its pan fader is still one undo step",
           "[mixer][gestures][undo]")
{
    Fixture f;
    const std::vector<std::string> all{f.ids[0], f.ids[1], "master"};
    const auto pan = [&] (double delta, const std::string& phase)
    { f.run ("mixer.adjust", {{"trackIds", all}, {"panDelta", delta}, {"gesture", {{"id", "p"}, {"phase", phase}}}}); };
    const auto pans = [&] { return f.read ("pan", all); };
    const auto steps = f.undoSteps();
    pan (0.1, "begin");
    pan (0.7, "update");
    CHECK (near (pans(), {0.7, 1, 0.7}));

    SECTION ("uninterrupted")
    {
        pan (0.2, "end");
        CHECK (f.undoSteps() == steps + 1);
        for (int i = 0; i < 2; ++i)
        {
            f.run ("edit.undo");
            CHECK (near (pans(), {0, 0.5, 0}));
            f.run ("edit.redo");
            CHECK (near (pans(), {0.2, 0.7, 0.2}));
        }
        CHECK (f.undoSteps() == steps + 1);
    }
    SECTION ("with another edit in between")
    {
        f.run ("mixer.setPan", {{"trackId", f.ids[0]}, {"pan", -1}});
        pan (0.2, "end");
        CHECK (near (pans(), {0.2, 0.7, 0.2}));
        const std::vector<Values> states{{0, 0.5, 0}, {0.7, 1, 0.7}, {-1, 1, 0.7}, {0.2, 0.7, 0.2}};
        CHECK (f.undoSteps() == steps + 3);
        for (std::size_t i = 3; i-- > 0;)
        {
            f.run ("edit.undo");
            CHECK (near (pans(), states[i]));
        }
        for (std::size_t i = 1; i < 4; ++i)
        {
            f.run ("edit.redo");
            CHECK (near (pans(), states[i]));
        }
    }
    SECTION ("undone during the gesture")
    {
        f.run ("edit.undo");
        CHECK (near (pans(), {0, 0.5, 0}));
        pan (0.3, "end");
        CHECK (near (pans(), {0.3, 0.8, 0.3}));
        CHECK (f.undoSteps() == steps + 1);
        f.run ("edit.undo");
        CHECK (near (pans(), {0, 0.5, 0}));
    }
}

TEST_CASE ("T-124 a mixer.adjust gesture keeps counting from its start", "[mixer][gestures][undo]")
{
    Fixture f;
    const auto steps = f.undoSteps();
    f.drag (5, "begin");

    SECTION ("after another edit")
    {
        f.run ("mixer.setVolume", {{"trackId", f.ids[0]}, {"volumeDb", -50}});
        CHECK (f.undoSteps() == steps + 2);
        f.drag (-1, "end");
        CHECK (near (f.volumes(), {-1, -7, -21}));
        CHECK (f.undoSteps() == steps + 3);
        f.run ("edit.undo");
        CHECK (near (f.volumes(), {-50, -1, -15}));
        f.run ("edit.undo");
        CHECK (near (f.volumes(), {5, -1, -15}));
        f.run ("edit.undo");
        CHECK (near (f.volumes(), start));
    }
    SECTION ("after edit.undo")
    {
        f.run ("edit.undo");
        CHECK (near (f.volumes(), start));
        f.drag (2, "end");
        CHECK (near (f.volumes(), {2, -4, -18}));
    }
    SECTION ("after a track was deleted; it is left out")
    {
        f.run ("track.delete", {{"trackId", f.ids[2]}});
        f.drag (2, "update");
        f.drag (1, "end");
        CHECK (near (f.read ("volumeDb", {f.ids[0], f.ids[1]}), {1, -5}));
        f.run ("edit.undo");
        f.run ("edit.undo"); // the deletion
        CHECK (near (f.volumes(), {5, -1, -15}));
    }
    SECTION ("after the engine closed it because it was idle")
    {
        const auto later = std::chrono::steady_clock::now() + std::chrono::hours (1);
        CHECK (f.dispatcher.closeIdleGestures (later) == std::vector<std::string>{"mixer.adjust"});
        CHECK (f.undoSteps() == steps + 1);
        SECTION ("and goes on")
        {
            f.drag (6, "update");
            CHECK (near (f.volumes(), {6, 0, -14}));
            f.drag (1, "end");
            CHECK (near (f.volumes(), {1, -5, -19}));
            CHECK (f.undoSteps() == steps + 2);
            f.drag (1, "end"); // no longer open: an ordinary change
            CHECK (near (f.volumes(), {2, -4, -18}));
        }
        SECTION ("and ends")
        {
            f.drag (1, "end");
            CHECK (near (f.volumes(), {1, -5, -19}));
        }
        SECTION ("and the id begins anew")
        {
            f.drag (1, "begin");
            CHECK (near (f.volumes(), {6, 0, -14}));
        }
        SECTION ("and the project is replaced: the rest changes nothing")
        {
            const auto path = f.testEngine.tempDir().file ("Adjust.vibe").getFullPathName().toStdString();
            f.run ("project.save", {{"path", path}});
            f.run ("project.open", {{"path", path}});
            f.drag (1, "update");
            f.drag (1, "end");
            CHECK (near (f.volumes(), {5, -1, -15}));
        }
    }
}

TEST_CASE ("T-124 a mixer.adjust gesture on nested groups goes on while they are moved and deleted (T-123)",
           "[mixer][gestures][undo][groups]")
{
    Fixture f; // ids: a track, its group, a return track
    const auto outer =
        f.run ("track.group", {{"trackIds", {f.ids[1]}}, {"name", "Outer"}}).at ("group").at ("id").get<std::string>();
    f.run ("mixer.setVolume", {{"trackId", outer}, {"volumeDb", -10}});
    // Automation of a group's volume does not hide or change its fader value.
    f.run ("automation.setPoints", {{"trackId", outer},
                                    {"target", "volume"},
                                    {"points", {{{"beat", 0}, {"value", -30}}, {{"beat", 4}, {"value", -40}}}}});
    const auto lane = f.channel (outer).at ("automation");
    f.ids = {f.ids[0], f.ids[1], outer, f.ids[2]};
    const Values begin{0, -6, -10, -20};
    REQUIRE (near (f.volumes(), begin));
    const auto before = f.run ("project.get").at ("tracks");
    const auto steps = f.undoSteps();

    // Each listed fader moves by the change, also a group's and those of the tracks in it.
    f.drag (3, "begin");
    CHECK (near (f.volumes(), {3, -3, -7, -17}));
    f.drag (14, "update");
    CHECK (near (f.volumes(), {6, 6, 4, -6}));

    SECTION ("a group leaves its group")
    {
        f.run ("track.move", {{"trackId", f.ids[1]}, {"index", 0}, {"parentId", nullptr}});
        f.drag (2, "update");
        CHECK (near (f.volumes(), {2, -4, -8, -18}));
        f.drag (1, "end");
        CHECK (near (f.volumes(), {1, -5, -9, -19}));
        CHECK (f.undoSteps() == steps + 3);
        f.run ("edit.undo");
        CHECK (near (f.volumes(), {6, 6, 4, -6}));
        CHECK_FALSE (f.channel (f.ids[1]).contains ("parentId"));
        f.run ("edit.undo");
        CHECK (near (f.volumes(), {6, 6, 4, -6}));
        CHECK (f.channel (f.ids[1]).at ("parentId") == outer);
    }
    SECTION ("the outer group is deleted with its tracks: only the return track is left")
    {
        f.run ("track.delete", {{"trackId", outer}});
        f.drag (2, "update");
        f.drag (1, "end");
        CHECK (near (f.read ("volumeDb", {f.ids[3]}), {-19}));
        CHECK (f.undoSteps() == steps + 3);
        f.run ("edit.undo");
        f.run ("edit.undo"); // the deletion
        CHECK (near (f.volumes(), {6, 6, 4, -6}));
        CHECK (f.channel (outer).at ("automation") == lane);
    }
    f.run ("edit.undo");
    CHECK (f.run ("project.get").at ("tracks") == before);
    for (int i = 0; i < 3; ++i)
        f.run ("edit.redo");
    CHECK (near (f.read ("volumeDb", {f.ids[3]}), {-19}));
}

TEST_CASE ("T-124 undo is exact when another client's gesture on a listed fader is open", "[mixer][gestures][undo]")
{
    Fixture f;
    const auto as = [&f] (vibe::commands::GestureOwner client, std::string_view method, const json& params)
    {
        f.dispatcher.context().setCaller (client);
        f.run (method, params);
        f.dispatcher.context().setCaller (0);
    };
    const auto set = [&] (double volumeDb, const std::string& phase)
    {
        as (2, "mixer.setVolume",
            {{"trackId", f.ids[0]}, {"volumeDb", volumeDb}, {"gesture", {{"id", "s"}, {"phase", phase}}}});
    };
    // With the master, the gesture also creates its pan fader.
    const bool creates = GENERATE (false, true);
    const bool adjustEndsFirst = GENERATE (true, false);
    CAPTURE (creates, adjustEndsFirst);
    const std::vector<std::string> all{f.ids[0], creates ? "master" : f.ids[1]};
    const auto adjust = [&] (double deltaDb, double panDelta, const std::string& phase)
    {
        as (1, "mixer.adjust",
            {{"trackIds", all},
             {"volumeDeltaDb", deltaDb},
             {"panDelta", panDelta},
             {"gesture", {{"id", "a"}, {"phase", phase}}}});
    };
    const auto state = [&] { return std::make_pair (f.read ("volumeDb", all), f.read ("pan", all)); };
    const auto same = [] (const auto& a, const auto& b)
    { return near (a.first, b.first) && near (a.second, b.second); };

    const auto before = state();
    const auto steps = f.undoSteps();
    set (-30, "begin");
    adjust (3, 0.2, "begin");
    CHECK (near (state().first, {-27, before.first[1] + 3}));
    adjust (5, 0.3, "update");
    if (adjustEndsFirst)
    {
        adjust (4, 0.1, "end");
        set (-20, "end");
    }
    else
    {
        set (-20, "end");
        adjust (4, 0.1, "end");
    }
    const auto after = state();
    CHECK (near (after.first, {adjustEndsFirst ? -20.0 : -26.0, before.first[1] + 4}));

    std::vector<decltype (state())> undone;
    while (f.undoSteps() > steps)
    {
        undone.push_back (state());
        f.run ("edit.undo");
    }
    CHECK (same (state(), before));
    for (; !undone.empty(); undone.pop_back())
    {
        f.run ("edit.redo");
        CHECK (same (state(), undone.back()));
    }
    CHECK (same (state(), after));
}

TEST_CASE ("T-124 mixer.adjust leaves no undo step when the master volume ends where it started",
           "[mixer][gestures][undo]")
{
    Fixture f;
    // Values whose fader position changes on the way to dB and back.
    const double volumeDb = GENERATE (-4.6, -5.0);
    CAPTURE (volumeDb);
    f.run ("mixer.setVolume", {{"trackId", "master"}, {"volumeDb", volumeDb}});
    const auto steps = f.undoSteps();
    const auto adjust = [&] (double deltaDb, const json& gesture)
    {
        json params{{"trackIds", {"master"}}, {"volumeDeltaDb", deltaDb}};
        if (!gesture.is_null())
            params["gesture"] = gesture;
        f.run ("mixer.adjust", params);
    };
    adjust (0, nullptr);
    CHECK (f.undoSteps() == steps);
    adjust (3, {{"id", "m"}, {"phase", "begin"}});
    CHECK (near (f.read ("volumeDb", {"master"}), {volumeDb + 3}));
    adjust (0, {{"id", "m"}, {"phase", "end"}});
    CHECK (near (f.read ("volumeDb", {"master"}), {volumeDb}));
    CHECK (f.undoSteps() == steps);
}

TEST_CASE ("T-124 a mixer.adjust gesture of a client that disconnects leaves one undo step", "[mixer][gestures][undo]")
{
    Fixture f;
    const auto steps = f.undoSteps();
    f.dispatcher.context().setCaller (7);
    f.drag (5, "begin");
    f.drag (-4, "update");
    f.dispatcher.context().setCaller (0);
    CHECK (f.dispatcher.closeGesturesOf (7) == std::vector<std::string>{"mixer.adjust"});
    CHECK (near (f.volumes(), {-4, -10, -24}));
    CHECK (f.undoSteps() == steps + 1);
    f.run ("edit.undo");
    CHECK (near (f.volumes(), start));
}

TEST_CASE ("T-124 mixer.adjust checks its params", "[mixer][gestures]")
{
    Fixture f;
    const auto refused = [&f] (const json& params, ErrorCode code)
    {
        const auto before = f.volumes();
        const auto result = f.dispatcher.dispatch ("mixer.adjust", params);
        INFO (params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        CHECK (near (f.volumes(), before));
    };
    refused ({{"trackIds", json::array()}, {"volumeDeltaDb", 1}}, ErrorCode::invalidParams);
    refused ({{"trackIds", f.ids}}, ErrorCode::invalidParams);
    refused ({{"trackIds", {f.ids[0], "999999"}}, {"volumeDeltaDb", 1}}, ErrorCode::trackNotFound);
    refused ({{"trackIds", f.ids}, {"volumeDeltaDb", 107}}, ErrorCode::invalidParams);

    // Other tracks or deltas under the same gesture id.
    f.drag (1, "begin");
    const json update{{"id", "g"}, {"phase", "update"}};
    refused ({{"trackIds", {f.ids[0]}}, {"volumeDeltaDb", 2}, {"gesture", update}}, ErrorCode::invalidParams);
    refused ({{"trackIds", f.ids}, {"panDelta", 0.5}, {"gesture", update}}, ErrorCode::invalidParams);
    f.run ("mixer.adjust",
           {{"trackIds", {f.ids[2], f.ids[0], f.ids[1]}}, {"volumeDeltaDb", 2}, {"gesture", update}}); // any order
    f.drag (0, "end");
    CHECK (near (f.volumes(), start));
}
