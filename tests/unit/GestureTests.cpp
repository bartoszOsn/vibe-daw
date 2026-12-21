// T-101: live control gestures (`gesture {id, phase}` on mixer.setVolume/setPan, send.setLevel, device.setParameter,
// clip.setGain, clip.setFades).
// AC3: each completed gesture leaves exactly one undo step whose undo restores the value from before the gesture; a
//      gesture abandoned without "end" (client disconnect, idle timeout) is closed and leaves at most one undo step.
// Also: every call applies its value at once (before "end"), errors, edit.batch refusal, ids per caller, gestures on
// automated targets (T-077), the gesture send.add starts, undo/redo/save while a gesture is open.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <functional>
#include <string>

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
        CHECK (near (level.read(), -30)); // the level the send was created with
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

    SECTION ("undo of another step while a gesture is open: the gesture still ends as one step")
    {
        call (f.dispatcher, "mixer.setVolume", volume.params (-3));
        const auto steps = f.undoSteps();
        f.gestureCall (gain, -4, "g", "begin");
        call (f.dispatcher, "edit.undo");
        CHECK (near (volume.read(), 0));
        CHECK (near (gain.read(), -4)); // the live value stays
        f.gestureCall (gain, -6, "g", "end");
        CHECK (f.undoSteps() == steps); // one undone, one added
        CHECK (f.undoDescription() == "clip.setGain");
        CHECK (call (f.dispatcher, "edit.getHistory").value ("canRedo", true) == false);
        call (f.dispatcher, "edit.undo");
        CHECK (near (gain.read(), 0));
        CHECK (near (volume.read(), 0));
    }
    SECTION ("redo while a gesture is open: the redone step and the gesture are separate steps")
    {
        call (f.dispatcher, "mixer.setVolume", volume.params (-3));
        call (f.dispatcher, "edit.undo");
        const auto steps = f.undoSteps();
        f.gestureCall (gain, -4, "g", "begin");
        call (f.dispatcher, "edit.redo");
        CHECK (near (volume.read(), -3));
        f.gestureCall (gain, -6, "g", "end");
        CHECK (f.undoSteps() == steps + 2);
        call (f.dispatcher, "edit.undo");
        CHECK (near (gain.read(), 0));
        CHECK (near (volume.read(), -3));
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
        // Closing client 7's gestures records one step each (start -> current value) and leaves client 8's open.
        const auto closed = f.dispatcher.closeGesturesOf (7);
        CHECK (closed.size() == 2);
        CHECK (f.undoSteps() == steps + 2);
        CHECK (context.gestures().size() == 1);
        CHECK (near (volume.read(), -7));
        call (f.dispatcher, "edit.undo");
        call (f.dispatcher, "edit.undo");
        CHECK (near (volume.read(), 0));
        CHECK (near (gain.read(), 0));
        CHECK (f.dispatcher.closeGesturesOf (7).empty()); // nothing left to close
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
        CHECK (f.dispatcher.closeGesturesOf (7).empty());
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
