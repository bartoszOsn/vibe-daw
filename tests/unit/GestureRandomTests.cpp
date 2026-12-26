// T-197 AC2: random overlapping gestures of several clients, on every command that takes a `gesture`, mixed with
// ordinary edits, edit.undo, edit.redo and gestures the engine closes. Undoing every step must end at the state before
// the sequence, and redoing must go through every state again. The sequences depend only on their seed (std::mt19937,
// no std distributions, whose results differ between platforms); a failure prints the seed and the calls.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::GestureOwner;
using vibe::test::pumpMessageLoop;

namespace
{
/** The command whose gesture is a preview (T-156): it is not part of the project until "end". */
constexpr const char* previewed = "notes.humanize";

/** Something a gesture can change: a command and the params it may be called with (the limits, and values that repeat
    often, so gestures often come back to where they started). */
struct Control
{
    std::string method;
    json fixed;                ///< the params every call has
    std::vector<json> choices; ///< the params that change
};

std::vector<json> values (const std::string& name, const std::vector<double>& numbers)
{
    std::vector<json> result;
    for (const auto number : numbers)
        result.push_back ({{name, number}});
    return result;
}

/** One project for all sequences: each one is undone completely before the next one starts. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string midi, audio, returnTrack, clip, midiClip, synth, gain, gainParameter, sampler, sound, layer;
    /** Controls that share values are in the same group. */
    std::vector<std::vector<Control>> groups;
    int baseSteps = 0;

    json call (const std::string& method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    std::string create (const std::string& method, const json& params, const std::string& what)
    {
        return call (method, params).at (what).at ("id").get<std::string>();
    }

    Fixture()
    {
        const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        REQUIRE (engineExe.existsAsFile());
        dispatcher.context().pluginScanner().workerExecutable = engineExe;
        call ("plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});

        call ("project.new");
        midi = create ("track.create", {{"kind", "midi"}}, "track");
        audio = create ("track.create", {{"kind", "audio"}}, "track");
        returnTrack = create ("track.create", {{"kind", "return"}}, "track");
        const auto wav = testEngine.tempDir().file ("take.wav");
        REQUIRE (vibe::test::writeSineWav (wav, 4.0)); // 8 beats
        const auto wavPath = wav.getFullPathName().toStdString();
        clip = create ("clip.importAudio", {{"trackId", audio}, {"filePath", wavPath}, {"start", 0}}, "clip");
        synth = create ("device.addInstrument", {{"trackId", midi}, {"pluginId", "synth"}}, "device");
        const auto plugins = call ("plugins.list").at ("plugins");
        for (const auto& plugin : plugins)
            if (plugin.at ("name") == "VibeTestGain")
                gain = create ("device.addEffect", {{"trackId", midi}, {"pluginId", plugin.at ("id")}}, "device");
        REQUIRE_FALSE (gain.empty());
        const auto parameters = call ("device.listParameters", {{"deviceId", gain}}).at ("parameters");
        for (const auto& parameter : parameters)
            if (parameter.at ("name") == "Gain")
                gainParameter = parameter.at ("id").get<std::string>();
        REQUIRE_FALSE (gainParameter.empty());
        const auto samplerTrack = create ("track.create", {{"kind", "midi"}}, "track");
        sampler = create ("device.addInstrument", {{"trackId", samplerTrack}, {"pluginId", "sampler"}}, "device");
        sound = create ("sampler.addSound", {{"deviceId", sampler}, {"sound", {{"filePath", wavPath}}}}, "sound");
        const auto rackTrack = create ("track.create", {{"kind", "midi"}}, "track");
        call ("rack.create", {{"trackId", rackTrack}});
        layer = create ("layer.add", {{"trackId", rackTrack}, {"name", "Layer"}}, "layer");
        midiClip = create ("clip.createMidi", {{"trackId", midi}, {"start", 0}, {"length", 4}}, "clip");
        auto notes = json::array();
        for (int i = 0; i < 12; ++i)
            notes.push_back ({{"pitch", 60 + i % 3}, {"start", i / 3}, {"length", 1}});
        call ("notes.add", {{"clipId", midiClip}, {"notes", notes}});
        pumpMessageLoop();
        baseSteps = undoSteps();
        addControls();
    }

    void addControls()
    {
        const std::vector<double> volumes{0, 0, -10, -4.6, -100, 6};
        const std::vector<double> pans{0, 0, -0.5, 0.3, -1, 1};
        const std::vector<double> levels{0, 0.25, 0.5, 1};
        const auto adjust = [] (const json& trackIds)
        {
            return Control{"mixer.adjust",
                           {{"trackIds", trackIds}},
                           {{{"volumeDeltaDb", 0}, {"panDelta", 0}},
                            {{"volumeDeltaDb", 6}, {"panDelta", -0.4}},
                            {{"volumeDeltaDb", -7.3}, {"panDelta", 2}},
                            {{"volumeDeltaDb", -100}, {"panDelta", 0}}}};
        };
        const auto adjustVolume = [] (const json& trackIds)
        { return Control{"mixer.adjust", {{"trackIds", trackIds}}, values ("volumeDeltaDb", {0, 3, -10, -100, 100})}; };
        const auto points = [] (const std::string& trackId, const std::string& target, double low, double high)
        {
            const auto point = [] (double beat, double value) { return json{{"beat", beat}, {"value", value}}; };
            return Control{"automation.setPoints",
                           {{"trackId", trackId}, {"target", target}, {"start", 0}, {"end", 4}},
                           {{{"points", json::array()}},
                            {{"points", {point (0, low)}}},
                            {{"points", {point (0, low), point (4, high)}}},
                            {{"points", {point (0, high), point (2, low), point (4, high)}}}}};
        };
        const auto parameter = [&levels] (const std::string& deviceId, const std::string& parameterId)
        {
            return Control{"device.setParameter",
                           {{"deviceId", deviceId}, {"parameterId", parameterId}},
                           values ("normalized", levels)};
        };

        groups = {
            {{"mixer.setVolume", {{"trackId", midi}}, values ("volumeDb", volumes)},
             {"mixer.setPan", {{"trackId", midi}}, values ("pan", pans)},
             adjust ({midi, audio}),
             points (midi, "volume", -100, 6),
             points (midi, "pan", -1, 1)},
            {{"mixer.setVolume", {{"trackId", "master"}}, values ("volumeDb", volumes)},
             {"mixer.setPan", {{"trackId", "master"}}, values ("pan", pans)}, // creates the pan fader
             adjust ({"master", midi}),
             adjustVolume ({"master", returnTrack}),
             points ("master", "pan", -1, 1),
             points ("master", "volume", -100, 6)},
            {{"send.setLevel", {{"trackId", midi}, {"returnTrackId", returnTrack}}, values ("levelDb", volumes)}},
            {parameter (synth, "level"), points (midi, "device:" + synth + ":level", 0, 1)},
            {parameter (gain, gainParameter), points (midi, "device:" + gain + ":" + gainParameter, 0, 1)},
            {{"clip.setGain", {{"clipId", clip}}, values ("gainDb", {0, 0, -6, -70, 24})},
             {"clip.setFades",
              {{"clipId", clip}},
              {{{"fadeIn", 0}}, {{"fadeIn", 4}}, {{"fadeOut", 0}}, {{"fadeOut", 4}}, {{"fadeIn", 1}, {"fadeOut", 0}}}},
             {"clip.setPitch",
              {{"clipId", clip}},
              {{{"semitones", 0}},
               {{"semitones", 7}},
               {{"semitones", -24}, {"cents", -50}},
               {{"semitones", 24}, {"cents", 12.5}},
               {{"semitones", 0}, {"cents", 20}}}}},
            {{"sampler.updateSound",
              {{"deviceId", sampler}, {"soundId", sound}},
              {{{"gainDb", 0}},
               {{"gainDb", -48}},
               {{"gainDb", 48}, {"pan", -1}},
               {{"pan", 0}},
               {{"startSeconds", 1}}}}},
            // T-138: a layer of a rack.
            {{"layer.update", {{"layerId", layer}}, {{{"name", "Layer"}}, {{"name", "Kick"}}, {{"name", "Snare"}}}},
             {"mixer.setVolume", {{"trackId", layer}}, values ("volumeDb", volumes)},
             {"mixer.setPan", {{"trackId", layer}}, values ("pan", pans)},
             adjust ({layer, midi})},
            {{"notes.humanize", // a preview (T-156): "end" makes the change, everything else must leave no trace
              {{"clipId", midiClip}},
              {{{"amount", 0}},
               {{"amount", 1}},
               {{"amount", 1}, {"seed", 2}, {"character", "keys"}},
               {{"timing", 0}},
               {{"amount", 1}, {"noteIds", {"n2", "n5", "n6"}}}}}},
        };
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    bool hasSend()
    {
        const auto tracks = call ("project.get").at ("tracks");
        for (const auto& track : tracks)
            if (track.at ("id") == midi)
                return !track.value ("sends", json::array()).empty();
        return false;
    }

    /** The automation curves in the project's state, in order: what project.save writes. A curve that undo or redo took
        out of its plugin's state would still play and be reported. */
    static void addSavedCurves (const juce::ValueTree& tree, json& curves)
    {
        for (const auto& child : tree)
        {
            if (child.hasType (tracktion::IDs::AUTOMATIONCURVE))
                curves.push_back ({tree[tracktion::IDs::id].toString().toStdString(),
                                   child[tracktion::IDs::paramID].toString().toStdString(), child.getNumChildren()});
            addSavedCurves (child, curves);
        }
    }

    /** Every value the controls can change, as clients see it, and the saved curves. Without previews (T-156): they
        are not part of the project, which undo steps describe. */
    json state()
    {
        const vibe::commands::PreviewRegistry::Pause withoutPreviews (dispatcher.context().previews());
        auto project = call ("project.get");
        project.erase ("dirty");
        // How far the pitched audio is made depends on the time, not on the edits (T-133).
        for (auto& track : project.at ("tracks"))
            if (track.contains ("clips"))
                for (auto& item : track.at ("clips"))
                    if (item.contains ("pitch"))
                    {
                        CHECK (item.at ("pitch").value ("state", "") != "failed");
                        item.at ("pitch").erase ("state");
                    }
        json result{{"project", project},
                    {"notes", call ("notes.list", {{"clipId", midiClip}})},
                    {"sounds", call ("sampler.getSounds", {{"deviceId", sampler}})}};
        for (const auto& [device, parameter] : {std::make_pair (synth, std::string ("level")), {gain, gainParameter}})
            result["parameters"].push_back (
                call ("device.getParameter", {{"deviceId", device}, {"parameterId", parameter}}));
        for (const auto& group : groups)
            for (const auto& control : group)
                if (control.method == "automation.setPoints")
                    result["lanes"].push_back (call ("automation.get", {{"trackId", control.fixed.at ("trackId")},
                                                                        {"target", control.fixed.at ("target")}}));
        result["savedCurves"] = json::array();
        addSavedCurves (dispatcher.context().project()->edit().state, result["savedCurves"]);
        return result;
    }
};

class Sequence
{
public:
    Sequence (Fixture& fixture, std::uint32_t seedToUse)
        : f (fixture)
        , seed (seedToUse)
        , random (seedToUse)
    {
    }

    void run()
    {
        const auto start = f.state();
        known = {{f.baseSteps, start}};

        // Few controls, so that gestures often meet on the same value; every group has its turn.
        const auto& group = f.groups[seed % f.groups.size()];
        for (int i = 0; i < 3; ++i)
            controls.push_back (&pick (group));
        controls.push_back (&pick (pick (f.groups)));

        for (int i = 0; i < 24; ++i)
            step();
        if (below (2) == 0)
            for (auto& [slot, open] : slots)
                gestureCall (slot, open, "end");
        closeIdle();
        CHECK (f.dispatcher.context().gestures().size() == 0);
        CHECK (f.dispatcher.context().previews().empty());

        std::vector<json> states{f.state()};
        while (f.undoSteps() > f.baseSteps)
        {
            dispatch (0, "edit.undo", json::object());
            states.push_back (f.state());
            compareWithKnown();
        }
        compare (states.back(), start, "undoing everything does not end at the start");
        states.pop_back();
        for (; !states.empty(); states.pop_back())
        {
            dispatch (0, "edit.redo", json::object());
            compare (f.state(), states.back(), "redo gives another state than undo");
        }
        while (f.undoSteps() > f.baseSteps)
            dispatch (0, "edit.undo", json::object());
        compare (f.state(), start, "undoing everything again does not end at the start");
    }

    std::set<std::string> methods; ///< the commands called with a gesture

private:
    using Slot = std::pair<GestureOwner, int>;
    struct Open
    {
        std::string id;
        const Control* control = nullptr;
    };

    Fixture& f;
    const std::uint32_t seed;
    std::mt19937 random;
    std::vector<const Control*> controls;
    std::map<Slot, Open> slots; ///< the gestures the clients have begun
    int gestureCount = 0;
    /** The state each number of undo steps stands for, as far as it was seen when the step was recorded. */
    std::map<int, json> known;
    std::string trace;

    std::size_t below (std::size_t count) { return random() % count; }

    template <typename T>
    const T& pick (const std::vector<T>& items)
    {
        return items[below (items.size())];
    }

    void dispatch (GestureOwner client, const std::string& method, const json& params)
    {
        trace += "\n  client " + std::to_string (client) + ": " + method + " " + params.dump();
        f.dispatcher.context().setCaller (client);
        const auto result = f.dispatcher.dispatch (method, params);
        f.dispatcher.context().setCaller (0);
        trace += "  -> " + std::to_string (f.undoSteps() - f.baseSteps) + " steps";
        if (!result.ok())
            FAIL ("seed " << seed << ": " << result.toJson().dump() << trace);
    }

    void compare (const json& now, const json& expected, const std::string& problem)
    {
        if (now != expected)
            FAIL ("seed " << seed << ": " << problem
                          << "\nfrom the expected state to this one: " << json::diff (expected, now).dump() << trace);
        CHECK (now == expected);
    }

    void compareWithKnown()
    {
        if (const auto it = known.find (f.undoSteps()); it != known.end())
            compare (f.state(), it->second, "undo or redo gives another state than the edit did");
    }

    /** After anything but a live call, which found `stepsBefore` undo steps: every change is recorded now, so the
        current state belongs to the newest step. */
    void noteState (int stepsBefore)
    {
        const auto steps = f.undoSteps();
        if (steps == stepsBefore)
            compareWithKnown(); // recorded nothing
        else
            forgetFrom (stepsBefore + 1); // the open gestures' changes may be a step of their own before the newest
        known[steps] = f.state();
    }

    void forgetFrom (int steps) { known.erase (known.lower_bound (steps), known.end()); }

    void gestureCall (const Slot& slot, const Open& open, const std::string& phase)
    {
        auto method = open.control->method;
        auto params = open.control->fixed;
        params.update (pick (open.control->choices));
        params["gesture"] = {{"id", open.id}, {"phase", phase}};
        if (method == "send.setLevel" && !f.hasSend())
        {
            // A knob turned from "no send" (send.add); a gesture whose send was removed cannot go on.
            if (phase != "begin")
                return;
            method = "send.add";
        }
        methods.insert (method);
        const auto steps = f.undoSteps();
        dispatch (slot.first, method, params);
        if (phase == "end")
            noteState (steps);
        else if (f.undoSteps() != steps) // created a fader or a send; its step covers what the gesture does next
            forgetFrom (steps + 1);
    }

    void closeIdle()
    {
        trace += "\n  all gestures idle";
        const auto steps = f.undoSteps();
        f.dispatcher.closeIdleGestures (std::chrono::steady_clock::now() + 2 * vibe::commands::previewIdleTimeout);
        slots.clear();
        noteState (steps);
    }

    void step()
    {
        const auto action = below (20);
        const auto steps = f.undoSteps();
        if (action < 13)
        {
            const Slot slot{1 + below (3), static_cast<int> (below (2))};
            if (const auto it = slots.find (slot); it != slots.end())
            {
                const bool ends = below (3) == 0;
                gestureCall (slot, it->second, ends ? "end" : "update");
                if (ends)
                    slots.erase (it);
                return;
            }
            const Open open{"g" + std::to_string (++gestureCount), pick (controls)};
            gestureCall (slot, open, "begin");
            slots[slot] = open;
        }
        else if (action == 13)
        {
            dispatch (0, "track.rename", {{"trackId", f.audio}, {"name", "Name " + std::to_string (below (100))}});
            noteState (steps);
        }
        else if (action == 14)
        {
            const auto& control = *pick (controls);
            if (control.method == "send.setLevel")
            {
                const auto method = f.hasSend() ? "send.remove" : "send.add";
                dispatch (0, method, control.fixed);
            }
            else
            {
                auto params = control.fixed;
                params.update (pick (control.choices));
                dispatch (0, control.method, params);
            }
            noteState (steps);
        }
        else if (action < 17)
        {
            if (f.undoSteps() > f.baseSteps)
            {
                dispatch (0, "edit.undo", json::object());
                if (f.undoSteps() == steps) // it undid the open gestures' changes, now the only step to redo
                    forgetFrom (steps + 1);
                compareWithKnown();
            }
        }
        else if (action == 17)
        {
            // The open gestures' changes drop the redo steps: then there is nothing to redo.
            trace += "\n  client 0: edit.redo";
            if (f.call ("edit.redo").at ("applied").get<bool>())
                compareWithKnown();
            else
                noteState (steps);
        }
        else if (action == 18)
        {
            const GestureOwner client = 1 + below (3);
            trace += "\n  client " + std::to_string (client) + " disconnects";
            const bool onlyPreviews =
                std::none_of (slots.begin(), slots.end(), [client] (const auto& entry)
                              { return entry.first.first == client && entry.second.control->method != previewed; });
            const auto before = f.state();
            const auto closed = f.dispatcher.closeGesturesOf (client);
            // A preview that is taken back (T-156) records nothing, so the changes of the gestures that stay open are
            // still not in a step. A closed gesture that records something puts them in one.
            if (std::any_of (closed.begin(), closed.end(),
                             [] (const std::string& method) { return method != previewed; }))
                noteState (steps);
            else
            {
                CHECK (f.undoSteps() == steps);
                if (onlyPreviews)
                    compare (f.state(), before, "taking a preview back changes the project");
            }
            std::erase_if (slots, [client] (const auto& entry) { return entry.first.first == client; });
            pumpMessageLoop (1);
        }
        else
            closeIdle();
    }
};
} // namespace

TEST_CASE ("T-197 AC2 random overlapping gestures of several clients undo to the start and redo every state",
           "[commands][gestures][undo][vst3]")
{
    Fixture f;
    std::set<std::string> methods;
    for (std::uint32_t seed = 1; seed <= 96; ++seed)
    {
        Sequence sequence (f, seed);
        sequence.run();
        methods.insert (sequence.methods.begin(), sequence.methods.end());
    }

    // Every command whose schema has a `gesture` was part of the sequences; a new one needs a control above.
    std::set<std::string> expected;
    const juce::File commands (juce::String::fromUTF8 (VIBE_SCHEMA_DIR) + "/commands");
    for (const auto& file : commands.findChildFiles (juce::File::findFiles, false, "*.json"))
    {
        const auto schema = json::parse (file.loadFileAsString().toStdString());
        if (schema.at ("params").value ("properties", json::object()).contains ("gesture"))
            expected.insert (schema.at ("name").get<std::string>());
    }
    CHECK (expected.size() >= 10);
    CHECK (methods == expected);
}
