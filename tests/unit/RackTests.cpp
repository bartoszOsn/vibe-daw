// T-138: the instrument rack (rack.create, layer.*, and the commands that take a layer's id), docs/decisions/T-138.md.
// The signal path of layers is tested in InstrumentLayerTests.cpp, editor windows in PluginEditorTests.cpp.

#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Layers.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Tracks.h"
#include "vibe/recovery/Autosave.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;
namespace te = tracktion;

namespace
{
constexpr double renderRate = 48000.0;
constexpr double c4 = 261.6255653;
constexpr double a5 = 880.0;
using Ids = std::vector<std::string>;

float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float diff = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    return diff;
}

float peakOf (const juce::AudioBuffer<float>& audio, int channel = 0)
{
    return audio.getMagnitude (channel, 0, audio.getNumSamples());
}

/** Amplitude of the sine at `frequency` in 100 ms from 0.1 s (Hann window). */
double toneAt (const juce::AudioBuffer<float>& audio, double frequency, int channel = 0)
{
    const auto length = static_cast<int> (0.1 * renderRate);
    REQUIRE (2 * length <= audio.getNumSamples());
    double re = 0.0, im = 0.0, weight = 0.0;
    for (int i = 0; i < length; ++i)
    {
        const auto window = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / length);
        const auto phase = juce::MathConstants<double>::twoPi * frequency * i / renderRate;
        re += window * std::cos (phase) * audio.getSample (channel, length + i);
        im += window * std::sin (phase) * audio.getSample (channel, length + i);
        weight += window;
    }
    return 2.0 * std::hypot (re, im) / weight;
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};

    explicit Fixture (vibe::AudioDeviceMode mode = vibe::AudioDeviceMode::none)
        : testEngine (mode)
    {
        run ("project.new"); // 120 BPM: a beat is 0.5 s
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        pumpMessageLoop (5);
        return result.value();
    }

    /** The command fails with `code` and changes nothing; returns the error's data. */
    json refused (std::string_view method, const json& params, ErrorCode code, const std::string& path = {})
    {
        const auto before = run ("project.get");
        const auto history = run ("edit.getHistory");
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        if (!path.empty())
            CHECK (result.error().data.at ("path") == path);
        CHECK (run ("project.get") == before);
        CHECK (run ("edit.getHistory") == history);
        return result.error().data;
    }

    vibe::model::Project& project() { return dispatcher.context().requireProject(); }
    te::Edit& edit() { return project().edit(); }

    int undoSteps() { return edit().getUndoManager().getUndoDescriptions().size(); }

    std::string scan (const char* folder, const std::string& name)
    {
        dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        run ("plugins.scan", {{"paths", {juce::String::fromUTF8 (folder).toStdString()}}});
        const auto plugins = run ("plugins.list").at ("plugins");
        for (const auto& plugin : plugins)
            if (plugin.at ("name") == name)
                return plugin.at ("id");
        FAIL ("no plugin " << name);
        return {};
    }

    std::string createTrack (const std::string& kind, const std::string& name)
    {
        return run ("track.create", {{"kind", kind}, {"name", name}}).at ("track").at ("id");
    }

    /** A MIDI track that holds C4 for 4 beats. */
    std::string midiTrack (const std::string& name = "Keys")
    {
        const auto id = createTrack ("midi", name);
        const auto clip = run ("clip.createMidi", {{"trackId", id}, {"start", 0}, {"length", 4}}).at ("clip").at ("id");
        run ("notes.add", {{"clipId", clip},
                           {"notes", json::array ({{{"pitch", 60}, {"start", 0}, {"length", 4}, {"velocity", 127}}})}});
        return id;
    }

    std::string addInstrument (const std::string& channel, const std::string& pluginId)
    {
        return run ("device.addInstrument", {{"trackId", channel}, {"pluginId", pluginId}}).at ("device").at ("id");
    }

    json rack (const std::string& trackId) { return run ("rack.create", {{"trackId", trackId}}); }

    json addLayer (const std::string& trackId, const std::string& pluginId, const std::string& name)
    {
        return run ("layer.add", {{"trackId", trackId}, {"pluginId", pluginId}, {"name", name}}).at ("layer");
    }

    json trackJson (const std::string& id)
    {
        const auto tracks = run ("project.get").at ("tracks");
        for (const auto& track : tracks)
            if (track.at ("id") == id)
                return track;
        FAIL ("no track " << id);
        return {};
    }
    json layers (const std::string& trackId) { return trackJson (trackId).value ("layers", json::array()); }
    json layerJson (const std::string& layerId)
    {
        const auto tracks = run ("project.get").at ("tracks");
        for (const auto& track : tracks)
            for (const auto& layer : track.value ("layers", json::array()))
                if (layer.at ("id") == layerId)
                    return layer;
        FAIL ("no layer " << layerId);
        return {};
    }

    std::string parameter (const std::string& deviceId, const std::string& name)
    {
        const auto parameters = run ("device.listParameters", {{"deviceId", deviceId}}).at ("parameters");
        for (const auto& found : parameters)
            if (found.at ("name") == name)
                return found.at ("id");
        FAIL ("no parameter " << name);
        return {};
    }
    void setGain (const std::string& deviceId, double gain)
    {
        run ("device.setParameter",
             {{"deviceId", deviceId}, {"parameterId", parameter (deviceId, "Gain")}, {"value", gain}});
    }

    te::AudioTrack& channel (const std::string& id)
    {
        auto* found = dynamic_cast<te::AudioTrack*> (vibe::model::findChannel (edit(), id));
        REQUIRE (found != nullptr);
        return *found;
    }

    /** Adds `count` layers without instruments to a rack in one step, faster than layer.add. */
    void fillRack (const std::string& trackId, int count)
    {
        if (!canFillRack)
            dispatcher.registerCustomCommand (
                {"test.fillRack", true},
                [this] (auto&, const json& params)
                {
                    auto& track = channel (params.at ("trackId").get<std::string>());
                    for (int i = 0; i < params.at ("count").get<int>(); ++i)
                    {
                        juce::ValueTree state (te::IDs::TRACK);
                        state.setProperty (te::IDs::name, "L", nullptr);
                        REQUIRE (edit().insertTrack (state, track.state,
                                                     track.state.getChild (track.state.getNumChildren() - 1),
                                                     nullptr) != nullptr);
                    }
                    return json::object();
                });
        canFillRack = true;
        run ("test.fillRack", {{"trackId", trackId}, {"count", count}});
    }

    /** The mix, or the given tracks alone. */
    juce::AudioBuffer<float> render (const Ids& tracks = {})
    {
        using vibe::analysis::AnalysisTarget;
        AnalysisTarget target;
        target.kind = tracks.empty() ? AnalysisTarget::Kind::master : AnalysisTarget::Kind::tracks;
        target.trackIds = tracks;
        vibe::analysis::AnalysisRenderOptions options;
        options.sampleRate = renderRate;
        auto result = vibe::analysis::renderForAnalysis (project(), target, 0.0, 4.0, options);
        INFO (result.message);
        REQUIRE (result.ok());
        return std::move (result.audio);
    }

    std::string pathOf (const juce::String& name)
    {
        return testEngine.tempDir().file (name).getFullPathName().toStdString();
    }
    void reopen()
    {
        const auto folder = pathOf ("Rack.vibe");
        run ("project.save", {{"path", folder}});
        run ("project.new");
        run ("project.open", {{"path", folder}});
    }

private:
    bool canFillRack = false;
};

/** A rack with two VibeTestSynths on a held C4: layer A is a sine of 0.5, layer B of 0.125, both in phase. */
struct TwoLayers : Fixture
{
    explicit TwoLayers (vibe::AudioDeviceMode mode = vibe::AudioDeviceMode::none)
        : Fixture (mode)
        , synth (scan (VIBE_TEST_PLUGINS_DIR, "VibeTestSynth"))
        , trackId (midiTrack())
    {
        deviceA = addInstrument (trackId, synth);
        layerA = rack (trackId).at ("layerId");
        const auto second = addLayer (trackId, synth, "B");
        layerB = second.at ("id");
        deviceB = second.at ("devices").at (0).at ("id");
        setGain (deviceB, 0.125);
    }

    std::string synth, trackId, deviceA, deviceB, layerA, layerB;
};

int numberIn (const juce::File& file)
{
    const auto parsed = json::parse (file.loadFileAsString().toStdString(), nullptr, false);
    INFO (file.getFullPathName());
    REQUIRE (parsed.is_object());
    return parsed.at ("formatVersion");
}

bool hasLayers (const juce::File& editFile)
{
    const auto text = editFile.loadFileAsString();
    REQUIRE (text.contains ("<TRACK"));
    return text.contains ("vibeRack");
}
} // namespace

// AC1 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC1 two layers with different instruments render as the sum of both alone", "[rack]")
{
    Fixture f;
    const auto testSynth = f.scan (VIBE_TEST_PLUGINS_DIR, "VibeTestSynth");
    const auto first = f.midiTrack ("VST3");
    f.addInstrument (first, testSynth);
    const auto second = f.midiTrack ("Built-in");
    f.addInstrument (second, "synth");
    const auto rackTrack = f.midiTrack ("Rack");
    f.rack (rackTrack);
    f.addLayer (rackTrack, testSynth, "VST3");
    f.addLayer (rackTrack, "synth", "Built-in");

    const auto firstAlone = f.render ({first});
    auto sum = f.render ({second});
    CHECK (peakOf (firstAlone) > 0.1f);
    CHECK (peakOf (sum) > 0.01f);
    CHECK (maxDifference (firstAlone, sum) > 0.1f);
    for (int ch = 0; ch < 2; ++ch)
        sum.addFrom (ch, 0, firstAlone, ch, 0, sum.getNumSamples());
    CHECK (maxDifference (f.render ({rackTrack}), sum) < 1.0e-6f);

    // The same in the mix (a render of all tracks), without the plain tracks.
    f.run ("track.delete", {{"trackId", first}});
    f.run ("track.delete", {{"trackId", second}});
    CHECK (maxDifference (f.render(), sum) < 1.0e-6f);
}

// AC2 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC2 wrapping an instrument keeps the render and its automation", "[rack]")
{
    Fixture f;
    const auto synth = f.scan (VIBE_TEST_PLUGINS_DIR, "VibeTestSynth");
    const auto id = f.midiTrack();
    const auto device = f.addInstrument (id, synth);
    const auto eq = f.run ("device.addEffect", {{"trackId", id}, {"pluginId", "eq"}}).at ("device").at ("id");
    f.run ("mixer.setVolume", {{"trackId", id}, {"volumeDb", -3}});
    const auto target = "device:" + device + ":" + f.parameter (device, "Gain");
    f.run ("automation.setPoints",
           {{"trackId", id},
            {"target", target},
            {"points", json::array ({{{"beat", 0}, {"value", 0.1}}, {{"beat", 4}, {"value", 0.9}}})}});
    const auto dry = f.render();
    CHECK (dry.getMagnitude (0, 48000, 48000) > 1.5f * dry.getMagnitude (0, 0, 12000)); // the automation is heard
    const auto before = f.trackJson (id);
    REQUIRE (before.at ("automation").size() == 1);
    CHECK (before.at ("automation").at (0).at ("pointCount") == 2);

    const auto created = f.run ("rack.create", {{"trackId", id}, {"name", "Lead"}});
    CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
    CHECK (maxDifference (f.render ({id}), dry) < 1.0e-6f);

    const auto track = created.at ("track");
    CHECK (track.at ("devices").at (0).at ("id") == created.at ("deviceId"));
    CHECK (track.at ("devices").at (0).at ("pluginId") == "rack");
    CHECK (track.at ("devices").at (1).at ("id") == eq);
    REQUIRE (track.at ("layers").size() == 1);
    const auto layer = track.at ("layers").at (0);
    CHECK (layer.at ("id") == created.at ("layerId"));
    CHECK (layer.at ("name") == "Lead");
    CHECK (layer.at ("kind") == "layer");
    CHECK (layer.at ("devices").at (0) == before.at ("devices").at (0)); // the same device with the same id
    CHECK (layer.at ("automation") == before.at ("automation"));         // with the hash of its points
    CHECK (track.at ("automation").empty());
    CHECK (f.trackJson (id) == track);

    f.run ("edit.undo");
    CHECK (f.trackJson (id) == before);
    CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
    f.run ("edit.redo");
    CHECK (f.trackJson (id) == track);
    CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
}

TEST_CASE ("T-138 wrapping an instrument takes its separate outputs along", "[rack]")
{
    Fixture f;
    const auto plugin = f.scan (VIBE_TEST_OUTPUTS_PLUGINS_DIR, "VibeTestOutputs");
    const auto id = f.midiTrack();
    const auto device = f.addInstrument (id, plugin);
    // T-142 adds the command that makes outputs.
    f.dispatcher.registerCustomCommand ({"test.addOutput", true},
                                        [&f, &id] (auto&, const json&)
                                        {
                                            juce::ValueTree state (te::IDs::TRACK);
                                            state.setProperty (te::IDs::name, "Kick", nullptr);
                                            state.setProperty (vibe::audio::outputBusProperty(), 0, nullptr);
                                            auto& track = f.channel (id);
                                            const auto inserted = f.edit().insertTrack (
                                                state, track.state,
                                                track.state.getChild (track.state.getNumChildren() - 1), nullptr);
                                            return json{{"id", inserted->itemID.toString().toStdString()}};
                                        });
    const auto output = f.run ("test.addOutput").at ("id").get<std::string>();
    f.run ("mixer.setVolume", {{"trackId", output}, {"volumeDb", -6}});
    const auto dry = f.render();
    REQUIRE (peakOf (dry) > 0.1f);
    const auto before = f.trackJson (id);
    CHECK (before.at ("layers").at (0).at ("kind") == "output");
    CHECK (before.at ("layers").at (0).at ("outputIndex") == 0);
    CHECK_FALSE (before.at ("layers").at (0).contains ("outputOf"));

    const auto layerId = f.rack (id).at ("layerId").get<std::string>();
    CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
    auto layers = f.layers (id);
    REQUIRE (layers.size() == 2);
    CHECK (layers.at (0).at ("id") == layerId);
    CHECK (layers.at (1).at ("id") == output);
    CHECK (layers.at (1).at ("outputOf") == layerId);

    SECTION ("undo")
    {
        f.run ("edit.undo");
        CHECK (f.trackJson (id) == before);
        CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
    }
    SECTION ("a copy of the layer has its own outputs")
    {
        const auto copy = f.run ("layer.duplicate", {{"layerId", layerId}}).at ("layer").at ("id");
        layers = f.layers (id);
        REQUIRE (layers.size() == 4);
        CHECK (layers.at (2).at ("id") == copy);
        CHECK (layers.at (3).at ("outputOf") == copy);
        CHECK (layers.at (3).at ("id") != output);
        CHECK (peakOf (f.render()) == Approx (2.0f * peakOf (dry)).margin (1.0e-4));
        f.run ("layer.remove", {{"layerId", copy}});
        CHECK (f.layers (id).size() == 2);
    }
    SECTION ("removing the plugin removes its outputs, and undo brings them back")
    {
        const auto wrapped = f.trackJson (id);
        f.run ("device.remove", {{"deviceId", device}});
        CHECK (f.layers (id).size() == 1);
        f.run ("edit.undo");
        CHECK (f.trackJson (id) == wrapped);
        CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
    }
    SECTION ("commands that an output refuses")
    {
        f.refused ("layer.remove", {{"layerId", output}}, ErrorCode::invalidParams, "params.layerId");
        f.refused ("layer.duplicate", {{"layerId", output}}, ErrorCode::invalidParams, "params.layerId");
        f.refused ("device.addInstrument", {{"trackId", output}, {"pluginId", "synth"}}, ErrorCode::invalidParams,
                   "params.trackId");
        CHECK (f.run ("layer.update", {{"layerId", output}, {"name", "Boom"}}).at ("layer").at ("name") == "Boom");
        CHECK (f.run ("layer.move", {{"layerId", output}, {"index", 0}}).at ("layerIds") == json (Ids{output}));
    }
}

// AC3 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC3 every layer command undoes and redoes", "[rack][undo]")
{
    TwoLayers f;
    const auto undoes = [&f] (std::string_view method, const json& params)
    {
        INFO (std::string (method) << " " << params.dump());
        const auto before = f.run ("project.get");
        const auto sound = f.render();
        const auto steps = f.undoSteps();
        const auto result = f.run (method, params);
        const auto after = f.run ("project.get");
        const auto changed = f.render();
        CHECK (after.at ("tracks") != before.at ("tracks"));
        CHECK (f.undoSteps() == steps + 1);
        CHECK (f.run ("edit.undo").at ("description").get<std::string>() == method);
        CHECK (f.run ("project.get").at ("tracks") == before.at ("tracks"));
        CHECK (maxDifference (f.render(), sound) < 1.0e-6f);
        f.run ("edit.redo");
        CHECK (f.run ("project.get").at ("tracks") == after.at ("tracks"));
        CHECK (maxDifference (f.render(), changed) < 1.0e-6f);
        return result;
    };

    const auto added =
        undoes ("layer.add", {{"trackId", f.trackId}, {"pluginId", f.synth}, {"name", "First"}, {"index", 0}});
    CHECK (added.at ("trackId") == f.trackId);
    const auto first = added.at ("layer").at ("id").get<std::string>();
    CHECK (f.layers (f.trackId).at (0) == added.at ("layer"));

    const auto moved = undoes ("layer.move", {{"layerId", first}, {"index", 2}});
    CHECK (moved == json ({{"trackId", f.trackId}, {"layerIds", {f.layerA, f.layerB, first}}}));
    CHECK (undoes ("layer.move", {{"layerId", first}, {"index", 1}}).at ("layerIds") ==
           json (Ids{f.layerA, first, f.layerB}));

    CHECK (undoes ("layer.update", {{"layerId", first}, {"name", "Renamed"}}).at ("layer").at ("name") == "Renamed");
    undoes ("mixer.setVolume", {{"trackId", first}, {"volumeDb", -12}});
    undoes ("mixer.setPan", {{"trackId", first}, {"pan", 0.5}});
    undoes ("mixer.adjust", {{"trackIds", {first, f.layerB}}, {"volumeDeltaDb", -3}});
    undoes ("track.setMute", {{"trackId", first}, {"muted", true}});
    undoes ("track.setSolo", {{"trackId", f.layerB}, {"soloed", true}});

    const auto copied = undoes ("layer.duplicate", {{"layerId", f.layerB}}).at ("layer");
    CHECK (copied.at ("id") != f.layerB);
    CHECK (copied.at ("devices").at (0).at ("id") != f.deviceB);
    CHECK (f.layers (f.trackId).at (3) == copied);
    undoes ("layer.remove", {{"layerId", copied.at ("id")}});

    undoes ("device.addInstrument", {{"trackId", first}, {"pluginId", "synth"}});
    undoes ("device.remove", {{"deviceId", f.deviceB}});
    CHECK (f.layers (f.trackId).size() == 3); // the layer stays, without an instrument
    undoes ("track.duplicate", {{"trackIds", {f.trackId}}});
    undoes ("track.delete", {{"trackId", f.trackId}});
}

TEST_CASE ("T-138 AC3 an empty rack is created and undone", "[rack][undo]")
{
    Fixture f;
    const auto id = f.midiTrack();
    const auto before = f.trackJson (id);
    CHECK_FALSE (before.contains ("layers"));
    const auto created = f.rack (id);
    CHECK_FALSE (created.contains ("layerId"));
    CHECK_FALSE (created.at ("track").contains ("layers"));
    CHECK (created.at ("track").at ("devices").size() == 1);
    CHECK (peakOf (f.render()) == 0.0f);
    f.run ("edit.undo");
    CHECK (f.trackJson (id) == before);
}

TEST_CASE ("T-138 AC3 removing or replacing the rack removes its layers in the same step", "[rack][undo]")
{
    TwoLayers f;
    const auto before = f.trackJson (f.trackId);
    const auto sound = f.render();
    const auto replace = GENERATE (false, true);
    if (replace)
        f.addInstrument (f.trackId, "synth");
    else
        f.run ("device.remove", {{"deviceId", before.at ("devices").at (0).at ("id")}});
    CHECK (f.layers (f.trackId).empty());
    CHECK (vibe::model::layerCount (f.edit()) == 0);
    f.run ("edit.undo");
    CHECK (f.trackJson (f.trackId) == before);
    CHECK (maxDifference (f.render(), sound) < 1.0e-6f);
}

TEST_CASE ("T-138 AC3 a rack with a VST3 layer survives save and open", "[rack][project]")
{
    TwoLayers f;
    // Only in the plugin's own state: "Quiet", 0.125.
    auto* external = dynamic_cast<te::ExternalPlugin*> (vibe::model::findDevice (f.edit(), f.deviceA)->plugin);
    REQUIRE (external != nullptr);
    external->getAudioPluginInstance()->setCurrentProgram (1);
    f.run ("mixer.setPan", {{"trackId", f.layerB}, {"pan", -0.5}});
    const auto sound = f.render();
    CHECK (peakOf (sound, 1) < 0.25f);

    SECTION ("save and open")
    {
        const auto before = f.run ("project.get").at ("tracks");
        f.reopen();
        CHECK (f.run ("project.get").at ("tracks") == before);
    }
    SECTION ("the plugin's state survives removing the layer and undo")
    {
        f.run ("layer.remove", {{"layerId", f.layerA}});
        f.run ("edit.undo");
    }
    SECTION ("the plugin's state survives deleting the track and undo")
    {
        f.run ("track.delete", {{"trackId", f.trackId}});
        f.run ("edit.undo");
    }
    SECTION ("the copy of the layer has the plugin's state")
    {
        f.run ("layer.duplicate", {{"layerId", f.layerA}});
        f.run ("layer.remove", {{"layerId", f.layerA}});
    }
    CHECK (maxDifference (f.render(), sound) < 1.0e-6f);
}

// AC4 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC4 layer mute, solo, volume and pan work live with gestures", "[rack][realtime]")
{
    TwoLayers f (vibe::AudioDeviceMode::nullRealtime);
    pumpMessageLoop (100); // the MIDI device-list update after start-up
    f.run ("transport.setLoop", {{"enabled", true}, {"start", 0}, {"length", 4}});
    f.run ("transport.play");
    auto& meter = vibe::model::findFader (f.channel (f.trackId))->meter();
    /** Waits until the track's peaks are these; the first readings may hold the time before the change. */
    const auto plays = [&] (double left, double right)
    {
        double l = 0.0, r = 0.0;
        for (int i = 0; i < 60; ++i)
        {
            pumpMessageLoop (50);
            const auto reading = meter.read();
            l = reading.peak[0];
            r = reading.peak[1];
            if (std::abs (l - left) < 0.01 && std::abs (r - right) < 0.01)
                return true;
        }
        UNSCOPED_INFO ("peaks " << l << ", " << r << " instead of " << left << ", " << right);
        return false;
    };
    const auto steps = [&f] { return f.undoSteps(); };
    CHECK (plays (0.625, 0.625));

    // Mute and solo within the rack.
    CHECK (f.run ("track.setMute", {{"trackId", f.layerA}, {"muted", true}}).at ("layer").at ("muted") == true);
    CHECK (plays (0.125, 0.125));
    f.run ("track.setSolo", {{"trackId", f.layerA}, {"soloed", true}}); // mute wins, and B is not soloed
    CHECK (plays (0.0, 0.0));
    f.run ("track.setMute", {{"trackId", f.layerA}, {"muted", false}});
    CHECK (plays (0.5, 0.5));
    CHECK (f.layerJson (f.layerA).at ("soloed") == true);
    f.run ("track.setSolo", {{"trackId", f.layerA}, {"soloed", false}});
    CHECK (plays (0.625, 0.625));

    // A drag is heard while it runs and is one undo step.
    const auto drag = [&] (std::string_view method, json params, const std::string& key, double from,
                           double to) -> std::function<void()>
    {
        const auto before = steps();
        params["gesture"] = {{"id", "drag"}, {"phase", "begin"}};
        params[key] = from;
        f.run (method, params);
        params["gesture"]["phase"] = "update";
        params[key] = to;
        f.run (method, params);
        CHECK (steps() == before);
        return [&f, &steps, method, params, before]() mutable
        {
            params["gesture"]["phase"] = "end";
            f.run (method, params);
            CHECK (steps() == before + 1);
        };
    };
    auto end = drag ("mixer.setVolume", {{"trackId", f.layerA}}, "volumeDb", -3.0, -20.0);
    CHECK (plays (0.175, 0.175));
    end();
    CHECK (f.layerJson (f.layerA).at ("volumeDb").get<double>() == Approx (-20.0).margin (0.01));
    f.run ("edit.undo");
    CHECK (f.layerJson (f.layerA).at ("volumeDb").get<double>() == Approx (0.0).margin (0.01));
    CHECK (plays (0.625, 0.625));

    f.run ("track.setMute", {{"trackId", f.layerB}, {"muted", true}});
    end = drag ("mixer.setPan", {{"trackId", f.layerA}}, "pan", -0.2, -1.0);
    CHECK (plays (0.5 * std::sqrt (2.0), 0.0));
    end();
    f.run ("edit.undo");
    CHECK (plays (0.5, 0.5));

    end = drag ("mixer.adjust", {{"trackIds", {f.layerA}}}, "volumeDeltaDb", -3.0, -20.0);
    CHECK (plays (0.05, 0.05));
    end();
    f.run ("edit.undo");
    CHECK (plays (0.5, 0.5));
    f.run ("transport.stop");
}

// AC5 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC5 a project with a rack or a layer is written with format version 2, others with 1",
           "[rack][project]")
{
    Fixture f;
    const auto folder = juce::File (f.pathOf ("Song.vibe"));
    const auto save = [&] { f.run ("project.save", {{"path", folder.getFullPathName().toStdString()}}); };
    const auto number = [&] { return numberIn (folder.getChildFile ("vibe.json")); };
    const auto versionNumber = [&] (const char* name)
    {
        const auto id = f.run ("version.save", {{"name", name}}).at ("version").at ("id").get<std::string>();
        return numberIn (folder.getChildFile ("versions").getChildFile (id).getChildFile ("version.json"));
    };

    // Groups, instruments and effects are no layers.
    const auto id = f.midiTrack();
    f.addInstrument (id, "synth");
    f.run ("track.group", {{"trackIds", {id}}, {"name", "Group"}});
    save();
    CHECK (number() == 1);
    CHECK (versionNumber ("Plain") == 1);

    const auto empty = f.createTrack ("midi", "Empty rack");
    f.rack (empty);
    save();
    CHECK (number() == 2);
    CHECK (versionNumber ("Empty rack") == 2);
    f.run ("track.delete", {{"trackId", empty}});
    save();
    CHECK (number() == 1);

    f.rack (id); // in a group
    save();
    CHECK (number() == 2);
    CHECK (versionNumber ("Layer") == 2);

    f.run ("project.new");
    f.run ("project.open", {{"path", folder.getFullPathName().toStdString()}});
    CHECK (f.layers (id).size() == 1);
    const auto versions = f.run ("version.list").at ("versions");
    REQUIRE (versions.size() == 3);
    f.run ("version.switch", {{"id", versions.at (0).at ("id")}});
    CHECK (f.layers (id).empty());
    f.run ("version.switch", {{"id", versions.at (2).at ("id")}});
    CHECK (f.layers (id).size() == 1);
}

TEST_CASE ("T-138 AC5 the format version looks for layers and racks only", "[rack][project]")
{
    using vibe::model::formatVersionFor;
    const auto numberOf = [] (const char* text)
    {
        const auto xml = juce::parseXML (juce::String (text));
        REQUIRE (xml != nullptr);
        return formatVersionFor (*xml);
    };
    CHECK (numberOf ("<EDIT><TRACK><PLUGIN type='vibeSynth'/><MIDICLIP/></TRACK></EDIT>") == 1);
    CHECK (numberOf ("<EDIT><FOLDERTRACK><TRACK/><FOLDERTRACK><TRACK/></FOLDERTRACK></FOLDERTRACK></EDIT>") == 1);
    CHECK (numberOf ("<EDIT><TRACK><TRACK/></TRACK></EDIT>") == 2);
    CHECK (numberOf ("<EDIT><FOLDERTRACK><FOLDERTRACK><TRACK><TRACK/></TRACK></FOLDERTRACK></FOLDERTRACK></EDIT>") ==
           2);
    CHECK (numberOf ("<EDIT><TRACK/><TRACK><PLUGIN type='vibeRack'/></TRACK></EDIT>") == 2);
}

TEST_CASE ("T-138 AC5 a crash between two writes of a save never leaves layers under a 1", "[rack][project]")
{
    Fixture f;
    const auto folder = juce::File (f.pathOf ("Song.vibe"));
    const auto editFile = folder.getChildFile (vibe::model::projectFiles::editFileName);
    const auto manifest = folder.getChildFile (vibe::model::projectFiles::manifestFileName);
    const auto id = f.midiTrack();
    const auto rises = GENERATE (true, false);
    const auto crashAt = GENERATE (1, 2);
    CAPTURE (rises, crashAt);
    if (!rises)
        f.rack (id);
    f.run ("project.save", {{"path", folder.getFullPathName().toStdString()}});
    REQUIRE (numberIn (manifest) == (rises ? 1 : 2));
    if (rises)
        f.rack (id);
    else
        f.run ("edit.undo");

    std::vector<juce::File> written;
    const auto result = vibe::model::saveProject (f.project(), folder,
                                                  [&] (const juce::File& file)
                                                  {
                                                      written.push_back (file);
                                                      return static_cast<int> (written.size()) == crashAt;
                                                  });
    REQUIRE (static_cast<int> (written.size()) == (rises ? crashAt : 1));
    CHECK (written.front() == (rises ? manifest : editFile));
    CHECK ((numberIn (manifest) == 2 || !hasLayers (editFile)));
    if (crashAt == 1)
        CHECK (numberIn (manifest) == 2); // in between: the number is up before the layers, and down after them
    CHECK (std::holds_alternative<std::monostate> (result) == (written.size() < static_cast<std::size_t> (crashAt)));
}

TEST_CASE ("T-138 AC5 a save that falls to format version 1 ends with a 1", "[rack][project]")
{
    Fixture f;
    const auto folder = juce::File (f.pathOf ("Song.vibe"));
    f.rack (f.midiTrack());
    f.run ("project.save", {{"path", folder.getFullPathName().toStdString()}});
    f.run ("edit.undo");
    f.run ("project.save");
    CHECK (numberIn (folder.getChildFile ("vibe.json")) == 1);
    CHECK_FALSE (hasLayers (folder.getChildFile (vibe::model::projectFiles::editFileName)));
}

TEST_CASE ("T-138 AC5 autosave: the format version of the copy, crashes between writes, and recovery",
           "[rack][autosave]")
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    using WriteStep = vibe::recovery::AutosaveManager::WriteStep;
    using vibe::recovery::AutosaveOutcome;
    vibe::test::TestEngine testEngine;
    const vibe::test::TempDir stateDir;
    const vibe::test::TempDir dir;
    const auto session = [&]
    {
        auto dispatcher = std::make_unique<CommandDispatcher> (testEngine.engine());
        dispatcher->enableAutosave (stateDir.path());
        return dispatcher;
    };
    const auto run = [] (CommandDispatcher& d, std::string_view method, const json& params = json::object())
    {
        const auto result = d.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    };
    const auto filesNamed = [&] (const juce::File& where, const juce::String& pattern)
    { return where.findChildFiles (juce::File::findFiles, true, pattern); };

    const auto rises = GENERATE (true, false);
    const auto saved = GENERATE (true, false); // the copy is in the project's folder, or beside recovery.json
    const auto crashAt = GENERATE (WriteStep::versionRaised, WriteStep::copyWritten, WriteStep::entryWritten);
    CAPTURE (rises, saved, static_cast<int> (crashAt));

    const auto folder = dir.file ("Song.vibe");
    std::vector<WriteStep> steps;
    {
        auto dispatcher = session();
        auto& d = *dispatcher;
        run (d, "project.new");
        if (saved)
            run (d, "project.save", {{"path", folder.getFullPathName().toStdString()}});
        const auto id = run (d, "track.create", {{"kind", "midi"}, {"name", "Keys"}}).at ("track").at ("id");
        if (!rises)
            run (d, "rack.create", {{"trackId", id}});
        auto now = Clock::now() + 121s;
        REQUIRE (d.runAutosave (now) == AutosaveOutcome::written);
        if (rises)
            run (d, "rack.create", {{"trackId", id}});
        else
            run (d, "edit.undo");

        d.context().autosave().crashPointForTests = [&] (WriteStep step)
        {
            steps.push_back (step);
            return step == crashAt;
        };
        now += 121s;
        const auto crashes = rises || crashAt != WriteStep::versionRaised; // no such step when the number falls
        CHECK (d.runAutosave (now) == (crashes ? AutosaveOutcome::failed : AutosaveOutcome::written));
        // The process is gone: also the final copy of the destructor gets no further.
        d.context().autosave().crashPointForTests = [] (WriteStep) { return true; };
        const auto entries = filesNamed (stateDir.path(), "recovery.json");
        const auto copies = filesNamed (saved ? folder.getChildFile ("recovery") : stateDir.path(), "*.tracktionedit");
        REQUIRE (entries.size() == 1);
        REQUIRE (copies.size() == 1);
        CHECK (steps.front() == (rises ? WriteStep::versionRaised : WriteStep::copyWritten));
        CHECK ((numberIn (entries[0]) == 2 || !hasLayers (copies[0])));
        if (rises)
            CHECK (hasLayers (copies[0]) == (crashAt != WriteStep::versionRaised));
        else if (crashAt != WriteStep::copyWritten)
            CHECK (numberIn (entries[0]) == 1);
    }

    // The next session offers the entry, and it opens.
    auto restarted = session();
    const auto entries = run (*restarted, "recovery.list").at ("entries");
    REQUIRE (entries.size() == 1);
    const auto restored = run (*restarted, "recovery.restore", {{"id", entries.at (0).at ("id")}});
    CHECK (restored.at ("project").at ("tracks").at (0).at ("name") == "Keys");
}

TEST_CASE ("T-138 AC5 autosave: a crash while the copy moves never leaves layers under a 1", "[rack][autosave]")
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    using WriteStep = vibe::recovery::AutosaveManager::WriteStep;
    using vibe::recovery::AutosaveOutcome;
    vibe::test::TestEngine testEngine;
    const vibe::test::TempDir stateDir;
    const vibe::test::TempDir dir;
    const auto folder = dir.file ("Song.vibe");
    const auto run = [] (CommandDispatcher& d, std::string_view method, const json& params = json::object())
    {
        const auto result = d.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    };

    const auto rises = GENERATE (true, false);
    const auto toProjectFolder = GENERATE (true, false); // else from there to the entry folder
    const auto crashAt = GENERATE (WriteStep::versionRaised, WriteStep::copyWritten, WriteStep::entryWritten);
    if (!rises && crashAt == WriteStep::versionRaised)
        return; // no such step when the number falls
    // The engine starts again after the crash. Only where recovery.json points at the project copy already: the entry
    // folder's old copy is what recovery falls back to if that one disappears.
    const auto restarts = GENERATE (false, true);
    if (restarts && !(toProjectFolder && crashAt == WriteStep::entryWritten))
        return;
    CAPTURE (rises, toProjectFolder, static_cast<int> (crashAt), restarts);

    auto dispatcher = std::make_unique<CommandDispatcher> (testEngine.engine());
    dispatcher->enableAutosave (stateDir.path());
    run (*dispatcher, "project.new");
    if (!toProjectFolder)
        run (*dispatcher, "project.save", {{"path", folder.getFullPathName().toStdString()}});
    const auto id = run (*dispatcher, "track.create", {{"kind", "midi"}, {"name", "Keys"}}).at ("track").at ("id");
    json rack;
    if (!rises)
    {
        rack = run (*dispatcher, "rack.create", {{"trackId", id}}).at ("track").at ("devices").at (0).at ("id");
        run (*dispatcher, "layer.add", {{"trackId", id}, {"pluginId", "synth"}});
    }
    auto now = Clock::now() + 121s;
    REQUIRE (dispatcher->runAutosave (now) == AutosaveOutcome::written);

    if (toProjectFolder)
    {
        // The project gets a folder while its copy stays, without the clean-up that follows a project.save.
        REQUIRE (std::holds_alternative<std::monostate> (
            vibe::model::saveProject (dispatcher->context().requireProject(), folder)));
        dispatcher->context().autosave().projectFileRead (folder);
    }
    else
    {
        // The project file changes after the crash, so the restored project has no folder (projectFileNewer).
        dispatcher.reset();
        REQUIRE (folder.getChildFile (vibe::model::projectFiles::editFileName).appendText ("\n"));
        dispatcher = std::make_unique<CommandDispatcher> (testEngine.engine());
        dispatcher->enableAutosave (stateDir.path());
        const auto entries = run (*dispatcher, "recovery.list").at ("entries");
        REQUIRE (entries.size() == 1);
        REQUIRE (entries.at (0).at ("projectFileNewer").get<bool>());
        run (*dispatcher, "recovery.restore", {{"id", entries.at (0).at ("id")}});
    }
    if (rises)
        run (*dispatcher, "rack.create", {{"trackId", id}});
    else
        run (*dispatcher, "device.remove", {{"deviceId", rack}});

    const auto entryNumber = [&]
    {
        const auto entries = stateDir.path().findChildFiles (juce::File::findFiles, true, "recovery.json");
        REQUIRE (entries.size() == 1);
        return numberIn (entries[0]);
    };
    const auto copies = [&]
    {
        auto found = stateDir.path().findChildFiles (juce::File::findFiles, true, "*.tracktionedit");
        found.addArray (
            folder.getChildFile ("recovery").findChildFiles (juce::File::findFiles, false, "*.tracktionedit"));
        return found;
    };

    auto& crashPoint = dispatcher->context().autosave().crashPointForTests;
    crashPoint = [crashAt] (WriteStep step) { return step == crashAt; };
    now += 121s;
    CHECK (dispatcher->runAutosave (now) == AutosaveOutcome::failed);
    CHECK (copies().size() == (crashAt == WriteStep::versionRaised ? 1 : 2)); // the old copy is still there
    CHECK (entryNumber() == 2);

    if (restarts)
    {
        crashPoint = [] (WriteStep) { return true; }; // the process is gone: no final copy
        dispatcher.reset();
        dispatcher = std::make_unique<CommandDispatcher> (testEngine.engine());
        dispatcher->enableAutosave (stateDir.path());
        const auto entries = run (*dispatcher, "recovery.list").at ("entries");
        REQUIRE (entries.size() == 1);
        REQUIRE_FALSE (entries.at (0).at ("projectFileNewer").get<bool>()); // it stays the folder's project
        run (*dispatcher, "recovery.restore", {{"id", entries.at (0).at ("id")}});
        REQUIRE (copies().size() == 2);

        // A second crash at the same point changes nothing.
        dispatcher->context().autosave().crashPointForTests = [crashAt] (WriteStep step) { return step == crashAt; };
        now = Clock::now() + 121s;
        CHECK (dispatcher->runAutosave (now) == AutosaveOutcome::failed);
        CHECK (copies().size() == 2);
        CHECK (entryNumber() == 2);
    }

    // Without a crash the old copy goes, and the number falls with the next autosave.
    dispatcher->context().autosave().crashPointForTests = nullptr;
    now += 121s;
    REQUIRE (dispatcher->runAutosave (now) == AutosaveOutcome::written);
    REQUIRE (copies().size() == 1);
    CHECK (hasLayers (copies()[0]) == rises);
    CHECK (entryNumber() == 2);
    run (*dispatcher, "track.create", {{"kind", "audio"}});
    now += 121s;
    REQUIRE (dispatcher->runAutosave (now) == AutosaveOutcome::written);
    CHECK (entryNumber() == (rises ? 2 : 1));
}

// AC6 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC6 layers do not change the number of tracks a project can hold", "[rack][limits]")
{
    Fixture f;
    const auto limit = vibe::model::maxArrangementTracks (f.edit());
    const auto rackTrack = f.createTrack ("midi", "Kit");
    f.rack (rackTrack);
    f.fillRack (rackTrack, vibe::model::maxLayersPerTrack);
    REQUIRE (vibe::model::layerCount (f.edit()) == vibe::model::maxLayersPerTrack);
    CHECK (vibe::model::maxArrangementTracks (f.edit()) == limit);
    CHECK (limit + (te::getAllTracks (f.edit()).size() - 1 - vibe::model::maxLayersPerTrack) == 400);

    for (int i = 1; i < limit; ++i)
        REQUIRE (f.dispatcher.dispatch ("track.create", {{"kind", "audio"}}).ok());
    CHECK (vibe::model::displayTracks (f.edit()).size() == limit);
    CHECK (f.refused ("track.create", {{"kind", "midi"}}, ErrorCode::limitExceeded) ==
           json ({{"what", "tracks"}, {"limit", limit}}));
}

TEST_CASE ("T-138 AC6 the limits of layers", "[rack][limits]")
{
    Fixture f;
    const auto a = f.createTrack ("midi", "A");
    f.rack (a);
    const auto layerId = f.addLayer (a, "synth", "First").at ("id").get<std::string>();
    f.fillRack (a, vibe::model::maxLayersPerTrack - 1);
    const auto perTrack = json ({{"what", "layers"}, {"limit", 128}});
    CHECK (f.refused ("layer.add", {{"trackId", a}}, ErrorCode::limitExceeded) == perTrack);
    CHECK (f.refused ("layer.duplicate", {{"layerId", layerId}}, ErrorCode::limitExceeded) == perTrack);

    // 7 copies fill the project: 8 * 128 = 1024.
    for (int i = 0; i < 7; ++i)
        REQUIRE (f.dispatcher.dispatch ("track.duplicate", {{"trackIds", {a}}}).ok());
    REQUIRE (vibe::model::layerCount (f.edit()) == 1024);
    const auto perProject = json ({{"what", "layers"}, {"limit", 1024}});
    const auto group = f.run ("track.group", {{"trackIds", {a}}, {"name", "G"}}).at ("group").at ("id");
    CHECK (f.refused ("track.duplicate", {{"trackIds", {a}}}, ErrorCode::limitExceeded) == perProject);
    CHECK (f.refused ("track.duplicate", {{"trackIds", {group}}}, ErrorCode::limitExceeded) == perProject);

    const auto b = f.createTrack ("midi", "B");
    f.addInstrument (b, "synth");
    CHECK (f.refused ("rack.create", {{"trackId", b}}, ErrorCode::limitExceeded) == perProject);
    f.run ("track.duplicate", {{"trackIds", {b}}}); // without layers there is room
    f.run ("layer.remove", {{"layerId", layerId}});
    f.rack (b);
}

// AC7 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC7 an instrument keeps its sidechain source in a rack", "[rack][sidechain]")
{
    Fixture f;
    const auto vocoder = f.scan (VIBE_TEST_SIDECHAIN_PLUGINS_DIR, "VibeTestSidechainSynth");
    const auto testSynth = f.scan (VIBE_TEST_PLUGINS_DIR, "VibeTestSynth");
    // The source plays A5 at 0.5 and is muted, so it is heard only through the sidechain: 0.25.
    const auto source = f.createTrack ("midi", "Voice");
    const auto clip =
        f.run ("clip.createMidi", {{"trackId", source}, {"start", 0}, {"length", 4}}).at ("clip").at ("id");
    f.run ("notes.add", {{"clipId", clip},
                         {"notes", json::array ({{{"pitch", 81}, {"start", 0}, {"length", 4}, {"velocity", 127}}})}});
    f.addInstrument (source, testSynth);
    f.run ("track.setMute", {{"trackId", source}, {"muted", true}});

    const auto id = f.midiTrack();
    const auto device = f.addInstrument (id, vocoder);
    f.run ("device.setSidechain", {{"deviceId", device}, {"sourceTrackId", source}});
    const auto dry = f.render();
    CHECK (toneAt (dry, c4) == Approx (0.25).margin (0.002));
    CHECK (toneAt (dry, a5) == Approx (0.25).margin (0.002));

    const auto layerId = f.rack (id).at ("layerId").get<std::string>();
    CHECK (f.layerJson (layerId).at ("devices").at (0).at ("sidechainSourceTrackId") == source);
    CHECK (maxDifference (f.render(), dry) < 1.0e-6f);
    CHECK (maxDifference (f.render ({id}), dry) < 1.0e-6f); // the source is not listed, but needed

    const auto copy = f.run ("layer.duplicate", {{"layerId", layerId}}).at ("layer");
    CHECK (copy.at ("devices").at (0).at ("sidechainSourceTrackId") == source);
    const auto both = f.render();
    CHECK (toneAt (both, c4) == Approx (0.5).margin (0.004));
    CHECK (toneAt (both, a5) == Approx (0.5).margin (0.004));

    SECTION ("deleting the source clears it in the same undo step")
    {
        const auto before = f.run ("project.get").at ("tracks");
        const auto steps = f.undoSteps();
        f.run ("track.delete", {{"trackId", source}});
        for (const auto& layer : f.layers (id))
            CHECK_FALSE (layer.at ("devices").at (0).contains ("sidechainSourceTrackId"));
        for (const auto& channel : {layerId, copy.at ("id").get<std::string>()})
            CHECK_FALSE (vibe::model::findInstrument (f.channel (channel))->getSidechainSourceID().isValid());
        CHECK (f.undoSteps() == steps + 1);
        f.run ("edit.undo");
        CHECK (f.run ("project.get").at ("tracks") == before);
        CHECK (maxDifference (f.render(), both) < 1.0e-6f);
    }
    SECTION ("a source copied in the same step is remapped, inside the layer too")
    {
        const auto copies = f.run ("track.duplicate", {{"trackIds", {source, id}}}).at ("tracks");
        REQUIRE (copies.size() == 2);
        for (const auto& layer : copies.at (1).at ("layers"))
            CHECK (layer.at ("devices").at (0).at ("sidechainSourceTrackId") == copies.at (0).at ("id"));
    }
    SECTION ("a loop through a layer is refused")
    {
        const auto compressor =
            f.run ("device.addEffect", {{"trackId", source}, {"pluginId", "compressor"}}).at ("device").at ("id");
        f.refused ("device.setSidechain", {{"deviceId", compressor}, {"sourceTrackId", id}}, ErrorCode::invalidParams,
                   "params.sourceTrackId");
    }
    SECTION ("save and open")
    {
        f.reopen();
        CHECK (maxDifference (f.render(), both) < 1.0e-6f);
    }
}

// AC8 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 AC8 a muted track with a soloed layer sounds the same everywhere", "[rack][sidechain]")
{
    TwoLayers f; // A 0.5, B 0.125
    const auto sidechain = f.scan (VIBE_TEST_SIDECHAIN_PLUGINS_DIR, "VibeTestSidechain");
    f.run ("track.setSolo", {{"trackId", f.layerA}, {"soloed", true}});
    const auto playback = f.render();
    CHECK (toneAt (playback, c4) == Approx (0.5).margin (0.001)); // only A

    // A group around the track, so the track can be reached as the source itself and through its group.
    const auto group = f.run ("track.group", {{"trackIds", {f.trackId}}, {"name", "G"}}).at ("group").at ("id");
    const auto listener = f.createTrack ("audio", "Listener"); // plays 0.5 * its source
    const auto device =
        f.run ("device.addEffect", {{"trackId", listener}, {"pluginId", sidechain}}).at ("device").at ("id");
    const auto heardFrom = [&] (const json& source)
    {
        f.run ("device.setSidechain", {{"deviceId", device}, {"sourceTrackId", source}});
        return toneAt (f.render(), c4);
    };

    f.run ("track.setMute", {{"trackId", f.trackId}, {"muted", true}});
    CHECK (maxDifference (f.render ({f.trackId}), playback) < 1.0e-6f); // listed, so heard although it is muted
    CHECK (heardFrom (f.trackId) == Approx (0.25).margin (0.001));
    CHECK (maxDifference (f.render ({f.trackId}), playback) < 1.0e-6f); // also while it is a source
    CHECK (heardFrom (group) == Approx (0.0).margin (0.001));           // muted: not a part of the group

    f.run ("track.setMute", {{"trackId", f.trackId}, {"muted", false}});
    f.run ("track.setMute", {{"trackId", group}, {"muted", true}});
    CHECK (heardFrom (group) == Approx (0.25).margin (0.001)); // B stays silent in the silent group
    CHECK (heardFrom (f.trackId) == Approx (0.25).margin (0.001));
    CHECK (maxDifference (f.render ({group}), playback) < 1.0e-6f);
    f.run ("track.setMute", {{"trackId", f.layerA}, {"muted", true}}); // mute wins over solo
    CHECK (heardFrom (group) == Approx (0.0).margin (0.001));
}

TEST_CASE ("T-138 AC8 a silent source follows the solos of its layers while it plays", "[rack][sidechain][realtime]")
{
    TwoLayers f (vibe::AudioDeviceMode::nullRealtime);
    const auto sidechain = f.scan (VIBE_TEST_SIDECHAIN_PLUGINS_DIR, "VibeTestSidechain");
    const auto group = f.run ("track.group", {{"trackIds", {f.trackId}}, {"name", "G"}}).at ("group").at ("id");
    f.run ("track.setMute", {{"trackId", group}, {"muted", true}});
    const auto listener = f.createTrack ("audio", "Listener");
    const auto device =
        f.run ("device.addEffect", {{"trackId", listener}, {"pluginId", sidechain}}).at ("device").at ("id");
    const auto source = GENERATE (false, true) ? group : json (f.trackId);
    CAPTURE (source == group);
    f.run ("device.setSidechain", {{"deviceId", device}, {"sourceTrackId", source}});
    pumpMessageLoop (100);
    f.run ("transport.setLoop", {{"enabled", true}, {"start", 0}, {"length", 4}});
    f.run ("transport.play");
    auto& meter = vibe::model::findFader (f.channel (listener))->meter();
    const auto plays = [&] (double expected)
    {
        double peak = 0.0;
        for (int i = 0; i < 60; ++i)
        {
            pumpMessageLoop (50);
            peak = meter.read().peak[0];
            if (std::abs (peak - expected) < 0.01)
                return true;
        }
        UNSCOPED_INFO ("peak " << peak << " instead of " << expected);
        return false;
    };
    CHECK (plays (0.3125));
    f.run ("track.setSolo", {{"trackId", f.layerB}, {"soloed", true}});
    CHECK (plays (0.0625));
    f.run ("layer.remove", {{"layerId", f.layerB}}); // and its solo with it
    CHECK (plays (0.25));
    f.run ("edit.undo");
    CHECK (plays (0.0625));
    f.run ("track.setSolo", {{"trackId", f.layerB}, {"soloed", false}});
    CHECK (plays (0.3125));
    f.run ("transport.stop");
}

// Commands ------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-138 rack and layer commands: defaults, refusals and error codes", "[rack][commands]")
{
    Fixture f;
    const auto midi = f.midiTrack();
    const auto audio = f.createTrack ("audio", "Audio");
    const auto back = f.createTrack ("return", "Return");
    const auto group = f.run ("track.group", {{"trackIds", {audio}}, {"name", "Group"}}).at ("group").at ("id");
    const auto trackPath = std::string ("params.trackId");
    const auto layerPath = std::string ("params.layerId");

    for (const auto& other : {json (audio), json (back), group, json ("master")})
    {
        f.refused ("rack.create", {{"trackId", other}}, ErrorCode::invalidParams, trackPath);
        f.refused ("layer.add", {{"trackId", other}}, ErrorCode::invalidParams, trackPath);
    }
    f.refused ("rack.create", {{"trackId", "999999"}}, ErrorCode::trackNotFound);
    f.refused ("layer.add", {{"trackId", midi}}, ErrorCode::invalidParams, trackPath); // no rack
    f.refused ("rack.create", {{"trackId", midi}, {"name", "Nothing"}}, ErrorCode::invalidParams, "params.name");
    f.rack (midi);
    f.refused ("rack.create", {{"trackId", midi}}, ErrorCode::invalidParams, trackPath);

    const auto layer = f.run ("layer.add", {{"trackId", midi}}).at ("layer");
    const auto layerId = layer.at ("id").get<std::string>();
    CHECK (layer.at ("devices").at (0).at ("pluginId") == "synth");
    CHECK (layer.at ("name") == layer.at ("devices").at (0).at ("name"));
    CHECK (layer.at ("volumeDb") == 0.0);
    CHECK (layer.at ("muted") == false);
    f.refused ("rack.create", {{"trackId", layerId}}, ErrorCode::invalidParams, trackPath);
    f.refused ("layer.add", {{"trackId", layerId}}, ErrorCode::invalidParams, trackPath);
    f.refused ("layer.add", {{"trackId", midi}, {"index", 2}}, ErrorCode::invalidParams, "params.index");
    f.refused ("layer.add", {{"trackId", midi}, {"name", " "}}, ErrorCode::invalidParams, "params.name");
    f.refused ("layer.add", {{"trackId", midi}, {"pluginId", "reverb"}}, ErrorCode::invalidParams, "params.pluginId");
    f.refused ("layer.add", {{"trackId", midi}, {"pluginId", "rack"}}, ErrorCode::invalidParams, "params.pluginId");
    f.refused ("device.addInstrument", {{"trackId", midi}, {"pluginId", "rack"}}, ErrorCode::invalidParams,
               "params.pluginId");

    for (const auto* method : {"layer.remove", "layer.duplicate", "layer.move", "layer.update"})
    {
        json params{{"layerId", midi}};
        if (method == std::string ("layer.move"))
            params["index"] = 0;
        f.refused (method, params, ErrorCode::invalidParams, layerPath);
        params["layerId"] = "999999";
        CHECK (f.refused (method, params, ErrorCode::trackNotFound).at ("layerId") == "999999");
        params["layerId"] = "master";
        f.refused (method, params, ErrorCode::trackNotFound);
    }
    f.refused ("layer.move", {{"layerId", layerId}, {"index", 1}}, ErrorCode::invalidParams, "params.index");
    f.refused ("layer.update", {{"layerId", layerId}, {"name", ""}}, ErrorCode::invalidParams, "params.name");

    // Commands for tracks name the track to use instead.
    const std::vector<std::pair<std::string, json>> trackCommands{{"track.rename", {{"name", "X"}}},
                                                                  {"track.delete", json::object()},
                                                                  {"track.setColor", {{"color", "#ff0000"}}},
                                                                  {"track.noteOn", {{"pitch", 60}}},
                                                                  {"clip.createMidi", {{"start", 0}, {"length", 4}}}};
    for (auto [method, params] : trackCommands)
    {
        params["trackId"] = layerId;
        f.refused (method, params, ErrorCode::invalidParams, trackPath);
        const auto message = f.dispatcher.dispatch (method, params).error().message;
        CHECK (message.find ("\"" + midi + "\"") != std::string::npos);
    }
    f.refused ("track.duplicate", {{"trackIds", {layerId}}}, ErrorCode::invalidParams, "params.trackIds[0]");
}

TEST_CASE ("T-138 commands on a layer return the layer, and notes play its rack", "[rack][commands]")
{
    TwoLayers f;
    const auto volume = f.run ("mixer.setVolume", {{"trackId", f.layerB}, {"volumeDb", -6}});
    CHECK_FALSE (volume.contains ("track"));
    CHECK (volume.at ("layer").at ("volumeDb").get<double>() == Approx (-6.0).margin (0.01));
    CHECK (f.run ("mixer.setPan", {{"trackId", f.layerB}, {"pan", 0.25}}).at ("layer").at ("id") == f.layerB);
    const auto levels = f.run ("mixer.adjust", {{"trackIds", {f.layerB, f.trackId}}, {"volumeDeltaDb", -1}});
    CHECK (levels.at ("levels").size() == 2);
    CHECK (f.layerJson (f.layerB).at ("volumeDb").get<double>() == Approx (-7.0).margin (0.01));
    CHECK (f.trackJson (f.trackId).at ("volumeDb").get<double>() == Approx (-1.0).margin (0.01));

    // The solo of a layer silences no other track.
    const auto other = f.midiTrack ("Other");
    f.addInstrument (other, f.synth);
    f.run ("track.setSolo", {{"trackId", f.layerB}, {"soloed", true}});
    CHECK (toneAt (f.render ({other}), c4) == Approx (0.5).margin (0.001));
    CHECK (toneAt (f.render(), c4) > 0.5);
    CHECK (f.trackJson (f.trackId).at ("soloed") == false);
}

TEST_CASE ("T-138 a kit is built in one edit.batch", "[rack][commands]")
{
    Fixture f;
    const auto id = f.midiTrack();
    f.addInstrument (id, "synth");
    const auto before = f.trackJson (id);
    const auto results =
        f.run ("edit.batch",
               {{"commands",
                 json::array ({{{"method", "rack.create"}, {"params", {{"trackId", id}}}},
                               {{"method", "layer.add"}, {"params", {{"trackId", id}, {"name", "Two"}}}},
                               {{"method", "layer.add"}, {"params", {{"trackId", id}, {"name", "Three"}}}}})}})
            .at ("results");
    REQUIRE (results.size() == 3);
    CHECK (results.at (1).at ("layer").at ("name") == "Two");
    CHECK (f.layers (id).size() == 3);
    f.run ("edit.undo");
    CHECK (f.trackJson (id) == before);
}

TEST_CASE ("T-138 version.diff says that layers differ, without details", "[rack][versions][diff]")
{
    TwoLayers f;
    f.run ("project.save", {{"path", f.pathOf ("Rack.vibe")}});
    f.run ("version.save", {{"name", "base"}});
    const auto diff = [&f] (const std::string& from, const std::string& to)
    { return f.run ("version.diff", {{"from", from}, {"to", to}}); };
    const auto same = diff ("v1", "current");
    CHECK (same.at ("changeCount") == 0);
    CHECK (same.at ("summary") == "No changes");

    const auto onlyLayers = [&] (const std::string& from, const std::string& to)
    {
        const auto result = diff (from, to);
        INFO (result.dump (2));
        CHECK (result.at ("summary") == "1 track with changed layers (not compared in detail).");
        REQUIRE (result.at ("changeCount") == 1);
        const auto& change = result.at ("changes").at (0);
        CHECK (change.at ("kind") == "trackLayers");
        CHECK (change.at ("trackId") == f.trackId);
        CHECK (change.at ("description") ==
               "The layers of the instrument on track \"Keys\" changed (layers are not compared in detail)");
    };
    const auto reports = [&] (std::string_view method, const json& params)
    {
        INFO (std::string (method) << " " << params.dump());
        f.run (method, params);
        onlyLayers ("v1", "current");
        onlyLayers ("current", "v1");
        f.run ("edit.undo");
        CHECK (diff ("v1", "current").at ("changeCount") == 0);
    };
    reports ("mixer.setVolume", {{"trackId", f.layerA}, {"volumeDb", -9}});
    reports ("mixer.setPan", {{"trackId", f.layerB}, {"pan", 0.5}});
    reports ("track.setMute", {{"trackId", f.layerB}, {"muted", true}});
    reports ("track.setSolo", {{"trackId", f.layerB}, {"soloed", true}});
    reports ("layer.add", {{"trackId", f.trackId}, {"pluginId", "synth"}});
    reports ("layer.remove", {{"layerId", f.layerB}});
    reports ("layer.move", {{"layerId", f.layerB}, {"index", 0}});
    reports ("layer.update", {{"layerId", f.layerB}, {"name", "Renamed"}});
    reports ("device.addInstrument", {{"trackId", f.layerB}, {"pluginId", "synth"}});
    reports ("device.setBypass", {{"deviceId", f.deviceB}, {"bypassed", true}});
    // A parameter of the wrapped instrument.
    reports ("device.setParameter",
             {{"deviceId", f.deviceA}, {"parameterId", f.parameter (f.deviceA, "Gain")}, {"value", 0.25}});

    // Other changes on the track are listed as before, beside the layers.
    f.setGain (f.deviceA, 0.25);
    f.run ("mixer.setVolume", {{"trackId", f.trackId}, {"volumeDb", -3}});
    f.run ("version.save", {{"name", "changed"}});
    const auto both = diff ("v1", "v2");
    CHECK (both.at ("changeCount") == 2);
    CHECK (both.at ("summary") == "1 track with changed layers (not compared in detail), 1 volume change.");
}
