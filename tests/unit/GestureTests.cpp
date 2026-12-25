// T-101: live control gestures (`gesture {id, phase}` on mixer.setVolume/setPan, send.setLevel, device.setParameter,
// clip.setGain, clip.setFades).
// AC3: each completed gesture leaves exactly one undo step whose undo restores the value from before the gesture; a
//      gesture abandoned without "end" (client disconnect, idle timeout) is closed and leaves at most one undo step.
// Also: every call applies its value at once (before "end"), errors, edit.batch refusal, ids per caller, gestures on
// automated targets (T-077), the gesture send.add starts, undo/redo/save while a gesture is open.
// T-107: AC1 a gesture interleaved with an ordinary edit, edit.undo or edit.redo undoes and redoes through exact
//        states (the T-102 split rule); AC2 without interleaving each gesture is still one undo step.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::commands::GestureOwner;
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

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

std::string catalogueId (CommandDispatcher& dispatcher, const std::string& name)
{
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    for (const auto& plugin : plugins)
        if (plugin.at ("name") == name)
            return plugin.at ("id").get<std::string>();
    FAIL ("plugin " << name << " is not in plugins.list");
    return {};
}

json gesture (const std::string& id, const std::string& phase)
{
    return json{{"id", id}, {"phase", phase}};
}

/** One kind of value a gesture can change: the command, its params for a value and how to read the value back. */
struct Control
{
    std::string method;
    std::function<json (double value)> params;
    std::function<double()> read;
};

/** A project with a MIDI track (built-in synth, VibeTestGain), a return track with a send from the MIDI track, and
    an audio track with a clip. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string midi;
    std::string returnTrack;
    std::string audio;
    std::string clip;
    std::string synth;
    std::string gain;
    std::string gainParameter;

    explicit Fixture (bool withVst3 = false)
    {
        if (withVst3)
        {
            const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
            REQUIRE (engineExe.existsAsFile());
            dispatcher.context().pluginScanner().workerExecutable = engineExe;
            const auto scanned = call (dispatcher, "plugins.scan",
                                       {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
            REQUIRE (scanned.at ("failed") == json::array());
        }

        call (dispatcher, "project.new");
        midi = trackId (call (dispatcher, "track.create", {{"kind", "midi"}}));
        returnTrack = trackId (call (dispatcher, "track.create", {{"kind", "return"}}));
        audio = trackId (call (dispatcher, "track.create", {{"kind", "audio"}}));
        synth = call (dispatcher, "device.addInstrument", {{"trackId", midi}, {"pluginId", "synth"}})
                    .at ("device")
                    .at ("id")
                    .get<std::string>();
        if (withVst3)
        {
            gain = call (dispatcher, "device.addEffect",
                         {{"trackId", midi}, {"pluginId", catalogueId (dispatcher, "VibeTestGain")}})
                       .at ("device")
                       .at ("id")
                       .get<std::string>();
            const auto parameters = call (dispatcher, "device.listParameters", {{"deviceId", gain}}).at ("parameters");
            for (const auto& parameter : parameters)
                if (parameter.at ("name") == "Gain")
                    gainParameter = parameter.at ("id").get<std::string>();
            REQUIRE_FALSE (gainParameter.empty());
        }
        call (dispatcher, "send.add", {{"trackId", midi}, {"returnTrackId", returnTrack}, {"levelDb", -12}});

        const auto wav = testEngine.tempDir().file ("take.wav");
        REQUIRE (vibe::test::writeSineWav (wav, 4.0));
        clip = call (dispatcher, "clip.importAudio", {{"trackId", audio}, {"filePath", pathOf (wav)}, {"start", 0}})
                   .at ("clip")
                   .at ("id")
                   .get<std::string>();
        pumpMessageLoop();
    }

    static std::string trackId (const json& result) { return result.at ("track").at ("id").get<std::string>(); }

    json project() { return call (dispatcher, "project.get"); }

    /** Adds a built-in effect to the MIDI track; returns its device id. */
    std::string addEffect (const std::string& pluginId)
    {
        return call (dispatcher, "device.addEffect", {{"trackId", midi}, {"pluginId", pluginId}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    }

    /** Gives a target two automation points (so automation sets it while playing, T-077); returns its lane. */
    json automate (const std::string& trackId, const std::string& target, double from, double to)
    {
        const json points = json::array (
            {json{{"beat", 0}, {"value", from}, {"curve", 0}}, json{{"beat", 4}, {"value", to}, {"curve", 0}}});
        call (dispatcher, "automation.setPoints", {{"trackId", trackId}, {"target", target}, {"points", points}});
        return lane (trackId, target);
    }

    json lane (const std::string& trackId, const std::string& target)
    {
        return call (dispatcher, "automation.get", {{"trackId", trackId}, {"target", target}}).at ("lane");
    }

    bool dirty() { return project().at ("dirty").get<bool>(); }

    json track (const std::string& id)
    {
        const auto tracks = project().at ("tracks");
        for (const auto& t : tracks)
            if (t.at ("id") == id)
                return t;
        FAIL ("no track " << id);
        return {};
    }

    json clipJson()
    {
        const auto clips = track (audio).at ("clips");
        for (const auto& c : clips)
            if (c.at ("id") == clip)
                return c;
        FAIL ("no clip " << clip);
        return {};
    }

    double parameter (const std::string& deviceId, const std::string& parameterId, const std::string& field)
    {
        return call (dispatcher, "device.getParameter", {{"deviceId", deviceId}, {"parameterId", parameterId}})
            .at ("parameter")
            .at (field)
            .get<double>();
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    std::string undoDescription()
    {
        return call (dispatcher, "edit.getHistory").value ("undoDescription", std::string());
    }

    Control trackVolume (const std::string& id)
    {
        return {"mixer.setVolume", [id] (double v) { return json{{"trackId", id}, {"volumeDb", v}}; },
                [this, id]
                {
                    return id == "master" ? project().at ("master").at ("volumeDb").get<double>()
                                          : track (id).at ("volumeDb").get<double>();
                }};
    }

    Control trackPan (const std::string& id)
    {
        return {"mixer.setPan", [id] (double v) { return json{{"trackId", id}, {"pan", v}}; },
                [this, id] {
                    return id == "master" ? project().at ("master").at ("pan").get<double>()
                                          : track (id).at ("pan").get<double>();
                }};
    }

    Control sendLevel()
    {
        return {"send.setLevel",
                [this] (double v) { return json{{"trackId", midi}, {"returnTrackId", returnTrack}, {"levelDb", v}}; },
                [this] { return track (midi).at ("sends").at (0).at ("levelDb").get<double>(); }};
    }

    Control clipGain()
    {
        return {"clip.setGain", [this] (double v) { return json{{"clipId", clip}, {"gainDb", v}}; },
                [this] { return clipJson().value ("gainDb", 0.0); }};
    }

    Control fade (const std::string& which)
    {
        return {"clip.setFades", [this, which] (double v) { return json{{"clipId", clip}, {which, v}}; },
                [this, which] { return clipJson().value (which, 0.0); }};
    }

    Control deviceParameter (const std::string& deviceId, const std::string& parameterId, const std::string& field)
    {
        return {"device.setParameter", [deviceId, parameterId, field] (double v)
                { return json{{"deviceId", deviceId}, {"parameterId", parameterId}, {field, v}}; },
                [this, deviceId, parameterId, field] { return parameter (deviceId, parameterId, field); }};
    }

    /** Sends one gesture call; returns the value the engine reports right after it. */
    double gestureCall (const Control& control, double value, const std::string& id, const std::string& phase)
    {
        auto params = control.params (value);
        params["gesture"] = gesture (id, phase);
        call (dispatcher, control.method, params);
        pumpMessageLoop (5);
        return control.read();
    }
};

bool near (double a, double b)
{
    return std::abs (a - b) < 1.0e-4;
}

/** AC3 for one control: begin/update/update/end from `start` through v1..v3 to `end`. */
void checkCompletedGesture (Fixture& f, const Control& control, double v1, double v2, double end)
{
    const auto start = control.read();
    const auto steps = f.undoSteps();
    INFO (control.method << " from " << start);

    // Every call applies its value at once, without an undo step.
    CHECK (near (f.gestureCall (control, v1, "g1", "begin"), v1));
    CHECK (f.undoSteps() == steps);
    CHECK (near (f.gestureCall (control, v2, "g1", "update"), v2));
    CHECK (near (f.gestureCall (control, v1, "g1", "update"), v1));
    CHECK (f.undoSteps() == steps);

    // "end" leaves exactly one undo step, named after the command.
    CHECK (near (f.gestureCall (control, end, "g1", "end"), end));
    CHECK (f.undoSteps() == steps + 1);
    CHECK (f.undoDescription() == control.method);

    // Its undo restores the value from before the gesture; redo brings the final value back.
    call (f.dispatcher, "edit.undo");
    pumpMessageLoop (5);
    CHECK (near (control.read(), start));
    CHECK (f.undoSteps() == steps);
    call (f.dispatcher, "edit.redo");
    pumpMessageLoop (5);
    CHECK (near (control.read(), end));
    CHECK (f.undoSteps() == steps + 1);
}
} // namespace

TEST_CASE ("T-101 AC3 each completed gesture leaves exactly one undo step that restores the value before the gesture",
           "[commands][gestures][undo]")
{
    Fixture f;

    SECTION ("track volume")
    {
        checkCompletedGesture (f, f.trackVolume (f.midi), -3, -12.5, -6);
    }
    SECTION ("track pan")
    {
        checkCompletedGesture (f, f.trackPan (f.midi), -0.25, 0.5, 0.75);
    }
    SECTION ("return track volume and pan")
    {
        checkCompletedGesture (f, f.trackVolume (f.returnTrack), -1, -20, -9);
        checkCompletedGesture (f, f.trackPan (f.returnTrack), 0.1, 0.2, -0.3);
    }
    SECTION ("master volume and pan")
    {
        checkCompletedGesture (f, f.trackVolume ("master"), -2, -4, -8);
        call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", 0.1}}); // adds the master pan fader
        checkCompletedGesture (f, f.trackPan ("master"), -0.5, -0.6, 0.4);
    }
    SECTION ("master pan before the master has its pan fader: the fader's creation is the gesture's one step")
    {
        const auto control = f.trackPan ("master");
        const auto steps = f.undoSteps();
        CHECK (near (f.gestureCall (control, -0.5, "m", "begin"), -0.5));
        CHECK (f.undoSteps() == steps + 1); // the fader is added (Master.h: on first use)
        CHECK (near (f.gestureCall (control, 0.2, "m", "update"), 0.2));
        CHECK (near (f.gestureCall (control, 0.4, "m", "end"), 0.4));
        CHECK (f.undoSteps() == steps + 1);
        call (f.dispatcher, "edit.undo");
        CHECK (near (control.read(), 0));
        call (f.dispatcher, "edit.redo");
        CHECK (near (control.read(), 0.4));
    }
    SECTION ("send level")
    {
        checkCompletedGesture (f, f.sendLevel(), -10, -3, 0);
    }
    SECTION ("clip gain")
    {
        checkCompletedGesture (f, f.clipGain(), -1, -2.5, 3);
    }
    SECTION ("clip fade-in and fade-out")
    {
        checkCompletedGesture (f, f.fade ("fadeIn"), 0.5, 1.5, 1);
        checkCompletedGesture (f, f.fade ("fadeOut"), 0.25, 2, 0.75);
    }
    SECTION ("built-in device parameter (synth level, plain value and normalized)")
    {
        checkCompletedGesture (f, f.deviceParameter (f.synth, "level", "value"), -6, -12, -3);
        checkCompletedGesture (f, f.deviceParameter (f.synth, "level", "normalized"), 0.25, 0.5, 0.75);
    }
    SECTION ("a gesture that ends where it started adds no undo step")
    {
        const auto control = f.trackVolume (f.midi);
        const auto steps = f.undoSteps();
        f.gestureCall (control, -10, "back", "begin");
        f.gestureCall (control, 0, "back", "end");
        CHECK (f.undoSteps() == steps);
        CHECK (near (control.read(), 0));
    }
    SECTION ("\"end\" without an open gesture is one ordinary undo step")
    {
        const auto control = f.clipGain();
        const auto steps = f.undoSteps();
        CHECK (near (f.gestureCall (control, -4, "only-end", "end"), -4));
        CHECK (f.undoSteps() == steps + 1);
        call (f.dispatcher, "edit.undo");
        CHECK (near (control.read(), 0));
    }
    SECTION ("a gesture whose track is deleted meanwhile records nothing")
    {
        const auto control = f.trackVolume (f.returnTrack);
        f.gestureCall (control, -10, "gone", "begin");
        call (f.dispatcher, "track.delete", {{"trackId", f.returnTrack}});
        const auto steps = f.undoSteps();
        CHECK (f.dispatcher.closeGesturesOf (0).empty());
        CHECK (f.undoSteps() == steps);
        CHECK (f.dispatcher.context().gestures().size() == 0);
    }
}

TEST_CASE ("T-101 AC3 a gesture on a built-in effect or EQ parameter is live and leaves one undo step",
           "[commands][gestures][undo]")
{
    Fixture f;
    SECTION ("built-in effect (compressor makeup)")
    {
        const auto compressor = f.addEffect ("compressor");
        checkCompletedGesture (f, f.deviceParameter (compressor, "makeup", "value"), 3, 9, 6);
        checkCompletedGesture (f, f.deviceParameter (compressor, "makeup", "normalized"), 0.1, 0.4, 0.2);
    }
    SECTION ("EQ (mid gain 1)")
    {
        const auto eq = f.addEffect ("eq");
        checkCompletedGesture (f, f.deviceParameter (eq, "mid1Gain", "value"), 3, -6, 4.5);
    }
}

TEST_CASE ("T-101 AC3 a completed VST3 parameter gesture leaves exactly one undo step",
           "[commands][gestures][undo][vst3]")
{
    Fixture f (true);
    SECTION ("not automated")
    {
        checkCompletedGesture (f, f.deviceParameter (f.gain, f.gainParameter, "normalized"), 0.25, 0.5, 0.75);
    }
    SECTION ("automated (T-077): the command value changes, the automation stays")
    {
        const auto target = "device:" + f.gain + ":" + f.gainParameter;
        const auto lane = f.automate (f.midi, target, 0.1, 0.9);
        checkCompletedGesture (f, f.deviceParameter (f.gain, f.gainParameter, "normalized"), 0.25, 0.5, 0.75);
        CHECK (f.lane (f.midi, target) == lane);
    }
}

// Review (T-077 rebase): a drag on an automated target changes the value set with commands (the explicit value),
// which automation never changes, without fighting the automation (its write-back would otherwise put the old value
// back); undo restores the value from before the gesture. The automation itself is untouched.
TEST_CASE ("T-101 a gesture on an automated target changes its command value and undo restores it",
           "[commands][gestures][undo][automation]")
{
    Fixture f;
    // `from` / `to`: the automation's values in the target's unit (device parameters: normalized).
    const auto checkAutomated = [&f] (const std::string& trackId, const std::string& target, const Control& control,
                                      double from, double to, double v1, double v2, double end)
    {
        const auto lane = f.automate (trackId, target, from, to);
        checkCompletedGesture (f, control, v1, v2, end);
        CHECK (f.lane (trackId, target) == lane);
    };

    SECTION ("built-in effect parameter")
    {
        const auto compressor = f.addEffect ("compressor");
        checkAutomated (f.midi, "device:" + compressor + ":makeup", f.deviceParameter (compressor, "makeup", "value"),
                        0, 1, 3, 9, 6);
    }
    SECTION ("EQ parameter")
    {
        const auto eq = f.addEffect ("eq");
        checkAutomated (f.midi, "device:" + eq + ":mid1Gain", f.deviceParameter (eq, "mid1Gain", "value"), 0.1, 0.9, 3,
                        -6, 4.5);
    }
    SECTION ("synth level")
    {
        checkAutomated (f.midi, "device:" + f.synth + ":level", f.deviceParameter (f.synth, "level", "value"), 0.2, 1,
                        -6, -12, -3);
    }
    SECTION ("send level")
    {
        checkAutomated (f.midi, "send:" + f.returnTrack, f.sendLevel(), -40, 0, -10, -3, 0);
    }
    SECTION ("master volume")
    {
        checkAutomated ("master", "volume", f.trackVolume ("master"), -24, 0, -2, -4, -8);
    }
    SECTION ("track volume and pan (automation carriers, not attached)")
    {
        checkAutomated (f.midi, "volume", f.trackVolume (f.midi), -24, 0, -3, -12.5, -6);
        checkAutomated (f.midi, "pan", f.trackPan (f.midi), -1, 1, -0.25, 0.5, 0.75);
    }
}

// Review finding 6: the gesture send.add starts (a knob turned from "no send"), continued with send.setLevel.
TEST_CASE ("T-101 a gesture started by send.add leaves one undo step for the creation and the drag",
           "[commands][gestures][undo]")
{
    Fixture f;
    const auto sends = [&f] { return f.track (f.audio).at ("sends"); };
    const json addParams{{"trackId", f.audio}, {"returnTrackId", f.returnTrack}, {"levelDb", -30}};
    const auto level = Control{"send.setLevel", [&f] (double v)
                               { return json{{"trackId", f.audio}, {"returnTrackId", f.returnTrack}, {"levelDb", v}}; },
                               [&sends] { return sends().at (0).at ("levelDb").get<double>(); }};
    const auto steps = f.undoSteps();

    auto begin = addParams;
    begin["gesture"] = gesture ("knob", "begin");
    call (f.dispatcher, "send.add", begin);
    CHECK (f.undoSteps() == steps + 1); // the creation
    CHECK (near (f.gestureCall (level, -20, "knob", "update"), -20));

    SECTION ("the creation is still the newest step: it alone covers the gesture")
    {
        CHECK (near (f.gestureCall (level, -6, "knob", "end"), -6));
        CHECK (f.undoSteps() == steps + 1);
        CHECK (f.dispatcher.context().gestures().size() == 0);
        call (f.dispatcher, "edit.undo");
        CHECK (sends() == json::array());
        call (f.dispatcher, "edit.redo");
        CHECK (near (level.read(), -6));
    }
    SECTION ("another step came after the creation: the drag is a step of its own")
    {
        call (f.dispatcher, "clip.setGain", {{"clipId", f.clip}, {"gainDb", -1}});
        CHECK (f.undoSteps() == steps + 2);
        CHECK (near (f.gestureCall (level, -6, "knob", "end"), -6));
        CHECK (f.undoSteps() == steps + 3);
        CHECK (f.undoDescription() == "send.setLevel");
        call (f.dispatcher, "edit.undo");
        // T-107: the clip.setGain step split the gesture (the creation, still the newest step then, covers the drag
        // up to -20), so the drag's own step starts at the level the send had when clip.setGain ran (was: -30).
        CHECK (near (level.read(), -20));
        call (f.dispatcher, "edit.undo");
        call (f.dispatcher, "edit.undo");
        CHECK (sends() == json::array());
        call (f.dispatcher, "edit.redo");
        call (f.dispatcher, "edit.redo");
        call (f.dispatcher, "edit.redo");
        CHECK (near (level.read(), -6));
    }
}

// Review findings 4 and 6: undo, redo and save while a gesture is open.
TEST_CASE ("T-101 undo, redo and save while a gesture is open", "[commands][gestures][undo]")
{
    Fixture f;
    const auto volume = f.trackVolume (f.midi);
    const auto gain = f.clipGain();

    // T-107 (the T-102 split rule): edit.undo and edit.redo first record the gesture's change so far as a step of
    // its own. Was: edit.undo undid the step before the gesture and edit.redo redid it under the live value.
    SECTION ("undo of another step while a gesture is open: it undoes the gesture so far first")
    {
        call (f.dispatcher, "mixer.setVolume", volume.params (-3));
        const auto steps = f.undoSteps();
        f.gestureCall (gain, -4, "g", "begin");
        call (f.dispatcher, "edit.undo");
        CHECK (near (volume.read(), -3)); // the step before the gesture stays
        CHECK (near (gain.read(), 0));    // the gesture so far is undone
        f.gestureCall (gain, -6, "g", "end");
        CHECK (f.undoSteps() == steps + 1); // the rest of the gesture, from the restored gain
        CHECK (f.undoDescription() == "clip.setGain");
        CHECK (call (f.dispatcher, "edit.getHistory").value ("canRedo", true) == false);
        call (f.dispatcher, "edit.undo");
        CHECK (near (gain.read(), 0));
        CHECK (near (volume.read(), -3));
        call (f.dispatcher, "edit.undo");
        CHECK (near (volume.read(), 0));
    }
    SECTION ("redo while a gesture is open: the gesture's step so far drops the redo history")
    {
        call (f.dispatcher, "mixer.setVolume", volume.params (-3));
        call (f.dispatcher, "edit.undo");
        const auto steps = f.undoSteps();
        f.gestureCall (gain, -4, "g", "begin");
        CHECK (call (f.dispatcher, "edit.redo").at ("applied") == false);
        CHECK (near (volume.read(), 0));
        CHECK (near (gain.read(), -4));
        f.gestureCall (gain, -6, "g", "end");
        CHECK (f.undoSteps() == steps + 2); // the gesture up to the redo, then the rest of it
        call (f.dispatcher, "edit.undo");
        CHECK (near (gain.read(), -4));
        call (f.dispatcher, "edit.undo");
        CHECK (near (gain.read(), 0));
        CHECK (near (volume.read(), 0));
    }
    SECTION ("the first live write makes the project dirty; a save while a gesture is open keeps it dirty")
    {
        const auto file = pathOf (f.testEngine.tempDir().file ("gesture.vibe"));
        call (f.dispatcher, "project.save", {{"path", file}});
        CHECK_FALSE (f.dirty());
        f.gestureCall (gain, -4, "g", "begin");
        CHECK (f.dirty());

        call (f.dispatcher, "project.save", {{"path", file}});
        CHECK (f.dirty()); // the saved state (-4) is no undo step's state
        f.gestureCall (gain, -6, "g", "end");
        CHECK (f.dirty());
        call (f.dispatcher, "edit.undo");
        CHECK (near (gain.read(), 0));
        CHECK (f.dirty()); // differs from the file (-4)

        call (f.dispatcher, "edit.redo");
        call (f.dispatcher, "project.save", {{"path", file}});
        CHECK_FALSE (f.dirty()); // no gesture open: an ordinary save point
        call (f.dispatcher, "edit.undo");
        CHECK (f.dirty());
        call (f.dispatcher, "edit.redo");
        CHECK_FALSE (f.dirty());
    }
}

// Review finding 2: the open-gesture limit counts per connection.
TEST_CASE ("T-101 the open-gesture limit is per connection", "[commands][gestures]")
{
    Fixture f;
    auto& context = f.dispatcher.context();
    const auto volume = f.trackVolume (f.midi);

    context.setCaller (7);
    for (std::size_t i = 0; i < vibe::commands::maxOpenGestures; ++i)
    {
        auto params = volume.params (-1);
        params["gesture"] = gesture ("g" + std::to_string (i), "begin");
        // Each id is a gesture of its own, all on the same control.
        REQUIRE (f.dispatcher.dispatch ("mixer.setVolume", params).ok());
    }
    auto params = volume.params (-2);
    params["gesture"] = gesture ("one-more", "begin");
    const auto refused = f.dispatcher.dispatch ("mixer.setVolume", params);
    REQUIRE_FALSE (refused.ok());
    CHECK (refused.error().code == ErrorCode::limitExceeded);

    // Another connection is not blocked.
    context.setCaller (8);
    CHECK (f.dispatcher.dispatch ("mixer.setVolume", params).ok());
    context.setCaller (0);
}

TEST_CASE ("T-101 AC3 a gesture abandoned without end is closed and leaves at most one undo step",
           "[commands][gestures][undo]")
{
    Fixture f;
    auto& context = f.dispatcher.context();
    const auto volume = f.trackVolume (f.midi);
    const auto gain = f.clipGain();
    const auto steps = f.undoSteps();

    // Client 7 starts two gestures and never ends them; client 8 has one of its own with the same id.
    context.setCaller (7);
    f.gestureCall (volume, -5, "drag", "begin");
    f.gestureCall (volume, -7, "drag", "update");
    f.gestureCall (gain, 6, "other", "begin");
    context.setCaller (8);
    f.gestureCall (f.trackPan (f.midi), 0.5, "drag", "begin");
    context.setCaller (0);
    CHECK (context.gestures().size() == 3);
    CHECK (f.undoSteps() == steps);

    SECTION ("client disconnect")
    {
        // Closing client 7's gestures records their steps (start -> current value) and leaves client 8's open.
        // T-107: that step splits client 8's open gesture, so all three changes so far are one step (was: one step
        // per closed gesture, client 8's change still live).
        const auto closed = f.dispatcher.closeGesturesOf (7);
        CHECK (closed.size() == 2);
        CHECK (f.undoSteps() == steps + 1);
        CHECK (context.gestures().size() == 1);
        CHECK (near (volume.read(), -7));
        call (f.dispatcher, "edit.undo");
        CHECK (near (volume.read(), 0));
        CHECK (near (gain.read(), 0));
        CHECK (near (f.trackPan (f.midi).read(), 0));
        call (f.dispatcher, "edit.redo");
        CHECK (near (volume.read(), -7));
        CHECK (near (gain.read(), 6));
        CHECK (near (f.trackPan (f.midi).read(), 0.5));
        CHECK (f.dispatcher.closeGesturesOf (7).empty()); // nothing left to close
        CHECK (f.dispatcher.closeGesturesOf (8).empty()); // split, no call since: nothing more to record
    }

    SECTION ("idle timeout")
    {
        const auto now = std::chrono::steady_clock::now();
        CHECK (f.dispatcher.closeIdleGestures (now, std::chrono::hours (1)).empty());
        CHECK (context.gestures().size() == 3);
        const auto closed = f.dispatcher.closeIdleGestures (now + vibe::commands::gestureIdleTimeout);
        CHECK (closed.size() == 3);
        CHECK (f.undoSteps() == steps + 3);
        CHECK (context.gestures().size() == 0);
    }

    SECTION ("a closed gesture that changed nothing leaves no undo step")
    {
        context.setCaller (7);
        f.gestureCall (volume, 0, "drag", "update");
        f.gestureCall (gain, 0, "other", "update");
        context.setCaller (0);
        // T-107 review #1: the closed gestures record nothing, but the split of client 8's gesture is a new step, so
        // its command is returned (RpcServer::broadcastClosedGestures sends project.changed for it).
        CHECK (f.dispatcher.closeGesturesOf (7) == std::vector<std::string>{"mixer.setPan"});
        // T-107: closing gestures splits the other open ones before anything is recorded (like a no-op undoable
        // command, ADR-106), so client 8's change so far is a step of its own (was: no step at all). The closed
        // gestures add nothing.
        CHECK (f.undoSteps() == steps + 1);
        call (f.dispatcher, "edit.undo");
        CHECK (near (f.trackPan (f.midi).read(), 0));
        CHECK (near (volume.read(), 0));
        CHECK (near (gain.read(), 0));
        CHECK (f.undoSteps() == steps);
    }

    SECTION ("a new project forgets open gestures")
    {
        call (f.dispatcher, "project.new");
        CHECK (context.gestures().size() == 0);
    }
}

TEST_CASE ("T-101 gesture params are checked", "[commands][gestures]")
{
    Fixture f;
    const auto volume = f.trackVolume (f.midi);
    f.gestureCall (volume, -5, "g", "begin");

    SECTION ("an open gesture id cannot switch to another control")
    {
        auto params = f.trackPan (f.midi).params (0.5);
        params["gesture"] = gesture ("g", "update");
        const auto result = f.dispatcher.dispatch ("mixer.setPan", params);
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.gesture.id");
    }
    SECTION ("an empty id is refused")
    {
        auto params = volume.params (-1);
        params["gesture"] = gesture ("", "begin");
        const auto result = f.dispatcher.dispatch ("mixer.setVolume", params);
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::invalidParams);
    }
    SECTION ("gestures cannot be batched")
    {
        auto params = volume.params (-1);
        params["gesture"] = gesture ("b", "update");
        const auto result =
            f.dispatcher.dispatch ("edit.batch", {{"commands", {{{"method", "mixer.setVolume"}, {"params", params}}}}});
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.commands[0].params.gesture");
    }
    SECTION ("an invalid value fails and keeps the gesture open")
    {
        const auto result = f.dispatcher.dispatch (
            "clip.setFades", {{"clipId", f.clip}, {"fadeIn", 1000}, {"gesture", gesture ("fade", "begin")}});
        REQUIRE_FALSE (result.ok());
        CHECK (f.dispatcher.context().gestures().size() == 1); // only "g"
    }
}

// T-107: the T-102 split rule for T-101 value gestures. An ordinary undo step recorded while a gesture is open (here
// an ordinary write of the same value, edit.undo or edit.redo) first records the gesture's change so far as a step
// of its own; the gesture goes on from the state the interleaved command left. So undo-all and redo-all go through
// exactly the states the value had.
namespace
{
/** Undoes from the current state (states.back()) back to states.front(), then redoes to states.back(), checking the
    value after each step. */
void checkValueHistory (Fixture& f, const Control& control, const std::vector<double>& states)
{
    REQUIRE_FALSE (states.empty());
    for (auto i = states.size() - 1; i > 0; --i)
    {
        INFO (control.method << ": undo to state " << i - 1);
        CHECK (near (control.read(), states[i]));
        call (f.dispatcher, "edit.undo");
        pumpMessageLoop (5);
    }
    CHECK (near (control.read(), states.front()));
    for (std::size_t i = 1; i < states.size(); ++i)
    {
        INFO (control.method << ": redo to state " << i);
        call (f.dispatcher, "edit.redo");
        pumpMessageLoop (5);
        CHECK (near (control.read(), states[i]));
    }
    CHECK (call (f.dispatcher, "edit.getHistory").at ("canRedo") == false);
}

/** AC1 for one control: begin at v1, an ordinary write of the same value (x), then update and end at `end`. */
void checkInterleavedEdit (Fixture& f, const Control& control, double v1, double x, double end)
{
    const auto start = control.read();
    const auto steps = f.undoSteps();
    INFO (control.method << " from " << start);

    CHECK (near (f.gestureCall (control, v1, "drag", "begin"), v1));
    call (f.dispatcher, control.method, control.params (x));
    pumpMessageLoop (5);
    CHECK (near (control.read(), x));
    CHECK (f.undoSteps() == steps + 2); // the gesture so far, then the edit
    CHECK (f.dispatcher.context().gestures().size() == 1);

    // The gesture goes on from the edited value.
    CHECK (near (f.gestureCall (control, (x + end) / 2, "drag", "update"), (x + end) / 2));
    CHECK (near (f.gestureCall (control, end, "drag", "end"), end));
    CHECK (f.undoSteps() == steps + 3);
    CHECK (f.dispatcher.context().gestures().size() == 0);
    CHECK (f.undoDescription() == control.method);
    checkValueHistory (f, control, {start, v1, x, end});
}

/** AC1 with edit.undo and edit.redo during the gesture: `earlier` is an ordinary step of the same value before it. */
void checkInterleavedUndoRedo (Fixture& f, const Control& control, double earlier, double v1, double end)
{
    const auto start = control.read();
    INFO (control.method << " from " << start);
    call (f.dispatcher, control.method, control.params (earlier));
    pumpMessageLoop (5);
    const auto steps = f.undoSteps();

    CHECK (near (f.gestureCall (control, v1, "drag", "begin"), v1));
    // edit.undo undoes the gesture so far (a step of its own), not the earlier step.
    CHECK (call (f.dispatcher, "edit.undo").at ("applied") == true);
    pumpMessageLoop (5);
    CHECK (near (control.read(), earlier));
    CHECK (f.undoSteps() == steps);
    // Nothing live since: edit.redo brings the gesture's change so far back.
    CHECK (call (f.dispatcher, "edit.redo").at ("applied") == true);
    pumpMessageLoop (5);
    CHECK (near (control.read(), v1));
    CHECK (f.undoSteps() == steps + 1);

    // A live change, then edit.redo: the gesture's step so far drops the redo history (nothing to redo).
    call (f.dispatcher, "edit.undo");
    pumpMessageLoop (5);
    CHECK (near (f.gestureCall (control, end, "drag", "update"), end));
    CHECK (call (f.dispatcher, "edit.redo").at ("applied") == false);
    CHECK (near (control.read(), end));
    CHECK (f.undoSteps() == steps + 1);

    CHECK (near (f.gestureCall (control, end, "drag", "end"), end));
    CHECK (f.undoSteps() == steps + 1); // ended where the split left it: no step more
    CHECK (f.dispatcher.context().gestures().size() == 0);
    checkValueHistory (f, control, {start, earlier, end});
}
} // namespace

TEST_CASE ("T-107 AC1 each T-101 gesture interleaved with an ordinary edit of the same value undoes and redoes "
           "through exact states",
           "[commands][gestures][undo]")
{
    Fixture f;
    SECTION ("track volume")
    {
        checkInterleavedEdit (f, f.trackVolume (f.midi), -3, -12.5, -6);
    }
    SECTION ("track pan")
    {
        checkInterleavedEdit (f, f.trackPan (f.midi), -0.25, 0.5, 0.75);
    }
    SECTION ("return track volume")
    {
        checkInterleavedEdit (f, f.trackVolume (f.returnTrack), -1, -20, -9);
    }
    SECTION ("master volume")
    {
        checkInterleavedEdit (f, f.trackVolume ("master"), -2, -4, -8);
    }
    SECTION ("master pan")
    {
        call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", 0.1}}); // adds the master pan fader
        checkInterleavedEdit (f, f.trackPan ("master"), -0.5, -0.6, 0.4);
    }
    SECTION ("send level")
    {
        checkInterleavedEdit (f, f.sendLevel(), -10, -3, 0);
    }
    SECTION ("clip gain")
    {
        checkInterleavedEdit (f, f.clipGain(), -1, -2.5, 3);
    }
    SECTION ("clip fade-in and fade-out")
    {
        checkInterleavedEdit (f, f.fade ("fadeIn"), 0.5, 1.5, 1);
        checkInterleavedEdit (f, f.fade ("fadeOut"), 0.25, 2, 0.75);
    }
    SECTION ("built-in device parameters (synth level, compressor makeup, EQ gain)")
    {
        checkInterleavedEdit (f, f.deviceParameter (f.synth, "level", "value"), -6, -12, -3);
        checkInterleavedEdit (f, f.deviceParameter (f.synth, "level", "normalized"), 0.25, 0.5, 0.75);
        const auto compressor = f.addEffect ("compressor");
        checkInterleavedEdit (f, f.deviceParameter (compressor, "makeup", "value"), 3, 9, 6);
        const auto eq = f.addEffect ("eq");
        checkInterleavedEdit (f, f.deviceParameter (eq, "mid1Gain", "value"), 3, -6, 4.5);
    }
    SECTION ("an automated target (its command value)")
    {
        const auto target = "device:" + f.synth + ":level";
        const auto lane = f.automate (f.midi, target, 0.2, 1);
        checkInterleavedEdit (f, f.deviceParameter (f.synth, "level", "value"), -6, -12, -3);
        CHECK (f.lane (f.midi, target) == lane);
    }
    SECTION ("master pan before the master has its pan fader: the creation covers the gesture so far")
    {
        const auto control = f.trackPan ("master");
        const auto steps = f.undoSteps();
        CHECK (near (f.gestureCall (control, -0.5, "m", "begin"), -0.5));
        CHECK (f.undoSteps() == steps + 1); // the fader is added
        call (f.dispatcher, "mixer.setPan", control.params (0.2));
        CHECK (f.undoSteps() == steps + 2); // the split adds nothing while the creation is the newest step
        CHECK (near (f.gestureCall (control, 0.4, "m", "end"), 0.4));
        CHECK (f.undoSteps() == steps + 3);
        checkValueHistory (f, control, {0, -0.5, 0.2, 0.4});
    }
}

TEST_CASE ("T-107 AC1 edit.undo and edit.redo during each T-101 gesture keep every undo and redo state exact",
           "[commands][gestures][undo]")
{
    Fixture f;
    SECTION ("track volume")
    {
        checkInterleavedUndoRedo (f, f.trackVolume (f.midi), -3, -12.5, -6);
    }
    SECTION ("track pan")
    {
        checkInterleavedUndoRedo (f, f.trackPan (f.midi), -0.25, 0.5, 0.75);
    }
    SECTION ("master volume")
    {
        checkInterleavedUndoRedo (f, f.trackVolume ("master"), -2, -4, -8);
    }
    SECTION ("send level")
    {
        checkInterleavedUndoRedo (f, f.sendLevel(), -10, -3, 0);
    }
    SECTION ("clip gain")
    {
        checkInterleavedUndoRedo (f, f.clipGain(), -1, -2.5, 3);
    }
    SECTION ("clip fades")
    {
        checkInterleavedUndoRedo (f, f.fade ("fadeIn"), 0.5, 1.5, 1);
    }
    SECTION ("built-in device parameter")
    {
        checkInterleavedUndoRedo (f, f.deviceParameter (f.synth, "level", "value"), -6, -12, -3);
    }
}

TEST_CASE (
    "T-107 AC1 a VST3 parameter gesture interleaved with an ordinary edit undoes and redoes through exact states",
    "[commands][gestures][undo][vst3]")
{
    Fixture f (true);
    const auto control = f.deviceParameter (f.gain, f.gainParameter, "normalized");
    SECTION ("ordinary edit")
    {
        checkInterleavedEdit (f, control, 0.25, 0.5, 0.75);
    }
    SECTION ("edit.undo and edit.redo")
    {
        checkInterleavedUndoRedo (f, control, 0.25, 0.5, 0.75);
    }
}

// Reconciled with the send.add gesture (T-101 review finding 6): while the creation is the newest step it covers the
// gesture so far (its undo removes the send with the level it has then, its redo brings that level back), so a split
// then records nothing; the gesture goes on with a start from the state after the interleaved step.
TEST_CASE ("T-107 AC1 a gesture started by send.add and interleaved with an ordinary edit keeps every state exact",
           "[commands][gestures][undo]")
{
    Fixture f;
    const auto sends = [&f] { return f.track (f.audio).at ("sends"); };
    const auto level = Control{"send.setLevel", [&f] (double v)
                               { return json{{"trackId", f.audio}, {"returnTrackId", f.returnTrack}, {"levelDb", v}}; },
                               [&sends] { return sends().at (0).at ("levelDb").get<double>(); }};
    const auto steps = f.undoSteps();
    call (f.dispatcher, "send.add",
          {{"trackId", f.audio},
           {"returnTrackId", f.returnTrack},
           {"levelDb", -30},
           {"gesture", gesture ("knob", "begin")}});
    CHECK (near (f.gestureCall (level, -20, "knob", "update"), -20));

    SECTION ("an ordinary send.setLevel")
    {
        call (f.dispatcher, "send.setLevel", level.params (-10));
        CHECK (f.undoSteps() == steps + 2); // the creation, then the edit
        CHECK (near (f.gestureCall (level, -6, "knob", "end"), -6));
        CHECK (f.undoSteps() == steps + 3);
        call (f.dispatcher, "edit.undo");
        CHECK (near (level.read(), -10));
        call (f.dispatcher, "edit.undo");
        CHECK (near (level.read(), -20));
        call (f.dispatcher, "edit.undo");
        CHECK (sends() == json::array());
        call (f.dispatcher, "edit.redo");
        CHECK (near (level.read(), -20));
        call (f.dispatcher, "edit.redo");
        CHECK (near (level.read(), -10));
        call (f.dispatcher, "edit.redo");
        CHECK (near (level.read(), -6));
    }
    SECTION ("edit.undo and edit.redo")
    {
        call (f.dispatcher, "edit.undo"); // the creation, with the drag so far
        CHECK (sends() == json::array());
        call (f.dispatcher, "edit.redo");
        CHECK (near (level.read(), -20));
        CHECK (f.undoSteps() == steps + 1);
        CHECK (near (f.gestureCall (level, -6, "knob", "end"), -6));
        CHECK (f.undoSteps() == steps + 2);
        call (f.dispatcher, "edit.undo");
        CHECK (near (level.read(), -20));
        call (f.dispatcher, "edit.undo");
        CHECK (sends() == json::array());
        call (f.dispatcher, "edit.redo");
        call (f.dispatcher, "edit.redo");
        CHECK (near (level.read(), -6));
    }
}

TEST_CASE ("T-107 AC2 without interleaving each T-101 gesture is still exactly one undo step",
           "[commands][gestures][undo]")
{
    Fixture f;
    // Reads and the live calls of the gesture itself split nothing.
    checkCompletedGesture (f, f.trackVolume (f.midi), -3, -12.5, -6);
    checkCompletedGesture (f, f.trackPan (f.midi), -0.25, 0.5, 0.75);
    checkCompletedGesture (f, f.trackVolume ("master"), -2, -4, -8);
    checkCompletedGesture (f, f.sendLevel(), -10, -3, 0);
    checkCompletedGesture (f, f.clipGain(), -1, -2.5, 3);
    checkCompletedGesture (f, f.fade ("fadeIn"), 0.5, 1.5, 1);
    checkCompletedGesture (f, f.fade ("fadeOut"), 0.25, 2, 0.75);
    checkCompletedGesture (f, f.deviceParameter (f.synth, "level", "value"), -6, -12, -3);
    const auto steps = f.undoSteps();
    const auto volume = f.trackVolume (f.midi);
    f.gestureCall (volume, -9, "read", "begin");
    call (f.dispatcher, "edit.getHistory");
    call (f.dispatcher, "project.get");
    f.gestureCall (volume, -10, "read", "end");
    CHECK (f.undoSteps() == steps + 1);
}

// T-163: a point in a graph of the UI changes two parameters, each with its own gesture. The UI (endTogether in
// ui/src/engine/liveGesture.ts) relies on the split rule for one undo step: the first "end" that arrives while the
// other gesture is open records both, so both must have their final values by then.
TEST_CASE ("T-163 AC2 two gestures that have their final values before the first end are one undo step",
           "[commands][gestures][undo]")
{
    Fixture f;
    const auto eq = f.addEffect ("eq");
    const auto frequency = f.deviceParameter (eq, "mid1Freq", "value");
    const auto gain = f.deviceParameter (eq, "mid1Gain", "value");
    const auto steps = f.undoSteps();
    const auto drag = [&] (double toFrequency, double toGain)
    {
        f.gestureCall (frequency, 1000, "x", "begin");
        f.gestureCall (gain, 3, "y", "begin");
        f.gestureCall (frequency, 700, "x", "update");
        f.gestureCall (frequency, toFrequency, "x", "update");
        f.gestureCall (gain, toGain, "y", "update");
        CHECK (f.undoSteps() == steps);
        f.gestureCall (frequency, toFrequency, "x", "end");
        f.gestureCall (gain, toGain, "y", "end");
        CHECK (near (frequency.read(), toFrequency));
        CHECK (near (gain.read(), toGain));
    };

    SECTION ("both changed")
    {
        drag (500, -6);
        CHECK (f.undoSteps() == steps + 1);
        call (f.dispatcher, "edit.undo");
        CHECK (near (frequency.read(), 3000));
        CHECK (near (gain.read(), 0));
        call (f.dispatcher, "edit.redo");
        CHECK (near (frequency.read(), 500));
        CHECK (near (gain.read(), -6));
    }
    SECTION ("one is back where it started")
    {
        drag (3000, -6);
        CHECK (f.undoSteps() == steps + 1);
        call (f.dispatcher, "edit.undo");
        CHECK (near (frequency.read(), 3000));
        CHECK (near (gain.read(), 0));
    }
    SECTION ("both are back where they started (a cancelled drag)")
    {
        drag (3000, 0);
        CHECK (f.undoSteps() == steps);
    }
    SECTION ("a repeated value keeps a resting gesture from closing as idle (LiveGesture::keepAlive)")
    {
        f.gestureCall (gain, 3, "y", "begin");
        const auto rested = std::chrono::steady_clock::now();
        pumpMessageLoop (5);
        f.gestureCall (gain, 3, "y", "update");
        CHECK (f.dispatcher.closeIdleGestures (rested + vibe::commands::gestureIdleTimeout).empty());
        CHECK (f.dispatcher.context().gestures().size() == 1);
        CHECK (f.undoSteps() == steps);
        f.gestureCall (gain, 3, "y", "end");
        CHECK (f.undoSteps() == steps + 1);
    }
}

// T-197: gestures of several clients that are open on the same value start from different values, but the value has one
// change (vibe::model::GestureRecording). GestureRandomTests.cpp covers every gesture command with random sequences.
TEST_CASE ("T-197 AC1 undo ends at the first start when a value is back there while two gestures are open on it",
           "[commands][gestures][undo]")
{
    Fixture f;
    const auto volume = f.trackVolume (f.midi);
    const auto steps = f.undoSteps();
    const auto as = [&f] (GestureOwner client, const Control& control, double value, const std::string& phase)
    {
        f.dispatcher.context().setCaller (client);
        f.gestureCall (control, value, "drag", phase);
        f.dispatcher.context().setCaller (0);
    };

    as (1, volume, -10, "begin");
    as (2, volume, 0, "begin");

    SECTION ("split by an ordinary edit")
    {
        call (f.dispatcher, "track.rename", {{"trackId", f.midi}, {"name", "Renamed"}});
        CHECK (f.undoSteps() == steps + 1); // the volume has not changed: only the new name
        SECTION ("both end where the first one started")
        {
            as (1, volume, 0, "end");
            as (2, volume, 0, "end");
            CHECK (f.undoSteps() == steps + 1);
            checkValueHistory (f, volume, {0, 0});
        }
        SECTION ("they end at other values")
        {
            as (1, volume, -4, "end");
            as (2, volume, -6, "end");
            CHECK (f.undoSteps() == steps + 3);
            checkValueHistory (f, volume, {0, 0, -4, -6});
        }
    }
    SECTION ("split at another value: one change from the first start")
    {
        as (2, volume, -5, "update");
        call (f.dispatcher, "track.rename", {{"trackId", f.midi}, {"name", "Renamed"}});
        CHECK (f.undoSteps() == steps + 2);
        as (1, volume, -5, "end");
        as (2, volume, -5, "end");
        checkValueHistory (f, volume, {0, -5, -5});
    }
    SECTION ("closed together: the first start counts, not the order of the last calls")
    {
        as (2, volume, -5, "update");
        as (1, volume, -7, "update");
        const auto closed =
            f.dispatcher.closeIdleGestures (std::chrono::steady_clock::now() + vibe::commands::gestureIdleTimeout);
        CHECK (closed == std::vector<std::string>{"mixer.setVolume"});
        CHECK (f.undoSteps() == steps + 1);
        checkValueHistory (f, volume, {0, -7});
    }
}

// Found by the random sequences: a gesture that ends where it started also has to leave what the redo steps rely on.
TEST_CASE ("T-197 AC2 a gesture that ends where it started keeps the steps that can be redone",
           "[commands][gestures][undo]")
{
    Fixture f;
    // An ordinary step may add a property that a default value does without; the gesture must not leave it behind.
    for (const auto& control : {f.trackPan (f.midi), f.sendLevel(), f.clipGain(), f.fade ("fadeIn"),
                                f.deviceParameter (f.synth, "level", "value")})
    {
        INFO (control.method);
        const auto start = control.read();
        call (f.dispatcher, control.method, control.params (0.5));
        call (f.dispatcher, "edit.undo");
        f.gestureCall (control, 1, "back", "begin");
        f.gestureCall (control, start, "back", "end");
        CHECK (near (control.read(), start));
        CHECK (call (f.dispatcher, "edit.redo").at ("applied") == true);
        CHECK (near (control.read(), 0.5));
        call (f.dispatcher, "edit.undo");
        CHECK (near (control.read(), start));
    }
}

TEST_CASE ("T-197 AC2 a gesture that clears a curve and fills it again keeps the order of the plugin's curves",
           "[commands][gestures][undo][automation]")
{
    Fixture f;
    const auto noPan = f.lane (f.midi, "pan");
    const auto volume = f.automate (f.midi, "volume", -20, -10);
    const auto pan = f.automate (f.midi, "pan", -1, 1); // its undo step finds the curve by its index
    const auto drag = [&f] (const json& points, const std::string& phase)
    {
        call (f.dispatcher, "automation.setPoints",
              {{"trackId", f.midi},
               {"target", "volume"},
               {"start", 0},
               {"end", 4},
               {"points", points},
               {"gesture", gesture ("drag", phase)}});
        pumpMessageLoop (5);
    };
    const auto step = [&f] (const std::string& method)
    {
        call (f.dispatcher, method);
        pumpMessageLoop (5);
    };
    // A curve is saved only while it is part of its plugin's state (the lanes would not show the difference).
    const auto volumeIsSaved = [&f]
    {
        auto* track = vibe::model::findTrack (f.dispatcher.context().project()->edit(), f.midi);
        REQUIRE (track != nullptr);
        return vibe::model::ensureFader (*track).volumeParameter().getCurve().state.getParent().isValid();
    };
    drag (json::array(), "begin");

    SECTION ("at another value")
    {
        drag (json::array ({json{{"beat", 2}, {"value", -6}}}), "end");
        const auto changed = f.lane (f.midi, "volume");
        step ("edit.undo");
        CHECK (f.lane (f.midi, "volume") == volume);
        step ("edit.undo");
        CHECK (f.lane (f.midi, "volume") == volume);
        CHECK (f.lane (f.midi, "pan") == noPan);
        CHECK (volumeIsSaved());
        step ("edit.redo");
        CHECK (f.lane (f.midi, "pan") == pan);
        step ("edit.redo");
        CHECK (f.lane (f.midi, "volume") == changed);
    }
    SECTION ("left empty")
    {
        drag (json::array(), "end");
        CHECK (f.lane (f.midi, "volume").at ("points").empty());
        CHECK (f.lane (f.midi, "pan") == pan);
        step ("edit.undo");
        CHECK (f.lane (f.midi, "volume") == volume);
        step ("edit.undo");
        CHECK (f.lane (f.midi, "volume") == volume);
        CHECK (f.lane (f.midi, "pan") == noPan);
        CHECK (volumeIsSaved());
        step ("edit.redo");
        step ("edit.redo");
        CHECK (f.lane (f.midi, "volume").at ("points").empty());
        CHECK (f.lane (f.midi, "pan") == pan);
    }
}

TEST_CASE ("T-197 AC2 undoing the first point of a VST3 parameter gives the value that was set at once",
           "[commands][gestures][undo][automation][vst3]")
{
    Fixture f (true);
    const auto control = f.deviceParameter (f.gain, f.gainParameter, "normalized");
    const auto start = control.read();
    call (f.dispatcher, "automation.setPoints",
          {{"trackId", f.midi},
           {"target", "device:" + f.gain + ":" + f.gainParameter},
           {"points", {{{"beat", 0}, {"value", 0.1}}}}});
    pumpMessageLoop (100); // Tracktion passes the point's value to the plugin
    CHECK (near (control.read(), start));
    call (f.dispatcher, "edit.undo");
    CHECK (near (control.read(), start));
}
