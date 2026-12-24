// T-137: prototype of instrument layers (racks and separate plugin outputs), docs/decisions/T-137.md.
// AC2: two instruments play the same MIDI clip through separate device chains into the track's devices, sample-aligned.
// AC1: evidence for every point the ADR compares, for layers as tracks inside the track (the decision) and for
// Tracktion's RackType (the alternative, last section).
// No command makes layers yet (T-138), so the tests build them in the model. The test-only plugins below stand for what
// T-140 adds. The benchmark is hidden ("vibe-tests [t137-benchmark]").

#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Automation.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Project.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Tracks.h"
#include "vibe/plugins/PluginCatalogue.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;

namespace
{
namespace te = tracktion;
constexpr double renderRate = 48000.0;
constexpr double c4 = 261.6255653;
constexpr double a5 = 880.0;

/** Base of the test-only plugins: a Tracktion plugin without parameters. */
class TestPlugin : public te::Plugin
{
public:
    using te::Plugin::Plugin;
    juce::String getName() const override { return "T-137 test"; }
    juce::String getSelectableDescription() override { return getName(); }
    void initialise (const te::PluginInitialisationInfo&) override {}
    void deinitialise() override {}
};

/** Inverts its input and is `latency` samples late, which it reports. */
class LateInverter final : public TestPlugin
{
public:
    using TestPlugin::TestPlugin;
    ~LateInverter() override { notifyListenersOfDeletion(); }
    static const char* getPluginName() { return "T-137 late inverter"; }
    static constexpr const char* xmlTypeName = "t137LateInverter";
    static constexpr int latency = 333;

    juce::String getPluginType() override { return xmlTypeName; }
    double getLatencySeconds() override { return latency / rate; }
    void initialise (const te::PluginInitialisationInfo& info) override
    {
        rate = info.sampleRate;
        delayed = {};
        position = 0;
    }
    void applyToBuffer (const te::PluginRenderContext& context) override
    {
        for (int i = 0; i < context.bufferNumSamples; ++i)
        {
            for (int ch = 0; ch < std::min (2, context.destBuffer->getNumChannels()); ++ch)
            {
                auto& kept = delayed[static_cast<std::size_t> (ch)][static_cast<std::size_t> (position)];
                auto* const sample = context.destBuffer->getWritePointer (ch, context.bufferStartSample + i);
                *sample = -std::exchange (kept, *sample);
            }
            position = (position + 1) % latency;
        }
    }

private:
    double rate = renderRate;
    std::array<std::array<float, latency>, 2> delayed{};
    int position = 0;
};

/** What T-140 puts in front of a layer's instrument: key and velocity range, fixed output note, and the keys that
    choke the layer. */
class LayerNotes final : public TestPlugin
{
public:
    explicit LayerNotes (te::PluginCreationInfo info)
        : TestPlugin (info)
        , lowKey (state.getProperty ("lowKey", 0))
        , highKey (state.getProperty ("highKey", 127))
        , lowVelocity (state.getProperty ("lowVelocity", 1))
        , highVelocity (state.getProperty ("highVelocity", 127))
        , outputNote (state.getProperty ("outputNote", -1))
        , chokedBy (state.getProperty ("chokedBy", -1))
    {
    }
    ~LayerNotes() override { notifyListenersOfDeletion(); }
    static const char* getPluginName() { return "T-137 layer notes"; }
    static constexpr const char* xmlTypeName = "t137LayerNotes";

    juce::String getPluginType() override { return xmlTypeName; }
    bool takesMidiInput() override { return true; }
    void applyToBuffer (const te::PluginRenderContext& context) override
    {
        auto& midi = *context.bufferForMidiMessages;
        te::MidiMessageArray passed;
        passed.isAllNotesOff = midi.isAllNotesOff;
        for (const auto& message : midi)
        {
            const auto key = message.getNoteNumber();
            if (message.isNoteOn() && key == chokedBy)
                passed.addMidiMessage (juce::MidiMessage::allSoundOff (1), message.getTimeStamp(), {});
            if (message.isNoteOn() && (key < lowKey || key > highKey || message.getVelocity() < lowVelocity ||
                                       message.getVelocity() > highVelocity))
                continue;
            auto copy = message;
            if (message.isNoteOnOrOff() && outputNote >= 0)
                copy.setNoteNumber (outputNote);
            passed.add (copy);
        }
        midi.swapWith (passed);
    }

private:
    const int lowKey, highKey, lowVelocity, highVelocity, outputNote, chokedBy;
};

/** An effect with a sidechain input: it plays that signal instead of its input. */
class SidechainListener final : public TestPlugin
{
public:
    using TestPlugin::TestPlugin;
    ~SidechainListener() override { notifyListenersOfDeletion(); }
    static const char* getPluginName() { return "T-137 sidechain listener"; }
    static constexpr const char* xmlTypeName = "t137SidechainListener";

    juce::String getPluginType() override { return xmlTypeName; }
    void getChannelNames (juce::StringArray* ins, juce::StringArray* outs) override
    {
        if (ins != nullptr)
            ins->addArray ({"L", "R", "Sidechain L", "Sidechain R"});
        if (outs != nullptr)
            outs->addArray ({"L", "R"});
    }
    void applyToBuffer (const te::PluginRenderContext& context) override
    {
        auto& audio = *context.destBuffer;
        for (int ch = 0; ch < 2; ++ch)
            if (ch + 2 < audio.getNumChannels())
                audio.copyFrom (ch, context.bufferStartSample, audio, ch + 2, context.bufferStartSample,
                                context.bufferNumSamples);
            else
                audio.clear (ch, context.bufferStartSample, context.bufferNumSamples);
    }
};

/** Counts the note-ons it gets. */
class NoteCounter final : public TestPlugin
{
public:
    using TestPlugin::TestPlugin;
    ~NoteCounter() override { notifyListenersOfDeletion(); }
    static const char* getPluginName() { return "T-137 note counter"; }
    static constexpr const char* xmlTypeName = "t137NoteCounter";
    static std::atomic<int>& count()
    {
        static std::atomic<int> notes{0};
        return notes;
    }
    juce::String getPluginType() override { return xmlTypeName; }
    bool takesMidiInput() override { return true; }
    void applyToBuffer (const te::PluginRenderContext& context) override
    {
        for (const auto& message : *context.bufferForMidiMessages)
            if (message.isNoteOn())
                ++count();
    }
};

float peakOf (const juce::AudioBuffer<float>& audio, double fromSecond = 0.0, double toSecond = 1.0e9)
{
    const auto start = std::min (static_cast<int> (fromSecond * renderRate), audio.getNumSamples());
    const auto end = static_cast<int> (std::min (toSecond * renderRate, static_cast<double> (audio.getNumSamples())));
    return end > start ? audio.getMagnitude (start, end - start) : 0.0f;
}

float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float diff = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    return diff;
}

/** Amplitude of the sine at `frequency` in 100 ms from `second` (Hann window, one channel). */
double toneAt (const juce::AudioBuffer<float>& audio, double frequency, double second = 0.1, int channel = 0)
{
    const auto start = static_cast<int> (second * renderRate);
    const auto length = static_cast<int> (0.1 * renderRate);
    REQUIRE (start + length <= audio.getNumSamples());
    double re = 0.0, im = 0.0, weight = 0.0;
    for (int i = 0; i < length; ++i)
    {
        const auto window = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / length);
        const auto phase = juce::MathConstants<double>::twoPi * frequency * i / renderRate;
        re += window * std::cos (phase) * audio.getSample (channel, start + i);
        im += window * std::sin (phase) * audio.getSample (channel, start + i);
        weight += window;
    }
    return 2.0 * std::hypot (re, im) / weight;
}

struct NoteSpec
{
    int pitch = 60;
    double start = 0.0;
    double length = 2.0;
    int velocity = 127;
};

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};

    explicit Fixture (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : testEngine (audioDevice)
    {
        auto& manager = testEngine.engine().getPluginManager();
        manager.createBuiltInType<LateInverter>();
        manager.createBuiltInType<LayerNotes>();
        manager.createBuiltInType<SidechainListener>();
        dispatcher.registerCustomCommand ({changeCommand, true},
                                          [this] (auto&, const json&)
                                          {
                                              pendingChange();
                                              return json::object();
                                          });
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

    vibe::model::Project& project() { return dispatcher.context().requireProject(); }
    te::Edit& edit() { return project().edit(); }

    /** Changes the model as one undoable command, as the commands of T-138 will. */
    void change (std::function<void()> what)
    {
        pendingChange = std::move (what);
        run (changeCommand);
    }
    void setVolume (te::AudioTrack& layer, float db)
    {
        change ([&] { vibe::model::setTrackVolumeDb (layer, db); });
    }
    void setPan (te::AudioTrack& layer, float pan)
    {
        change ([&] { vibe::model::setTrackPan (layer, pan); });
    }
    void setMuted (te::AudioTrack& layer, bool muted)
    {
        change ([&] { vibe::model::setTrackMuted (layer, muted); });
    }
    void setSolo (te::AudioTrack& layer, bool on)
    {
        change ([&] { layer.state.setProperty (vibe::audio::layerSoloProperty(), on, &edit().getUndoManager()); });
    }

    void scan (const char* folder)
    {
        dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        run ("plugins.scan", {{"paths", {juce::String::fromUTF8 (folder).toStdString()}}});
    }

    std::string pluginId (const std::string& name)
    {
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

    /** A MIDI track with one clip of 4 beats. */
    std::string midiTrack (const std::string& name, const std::vector<NoteSpec>& notes = {{}})
    {
        const auto id = createTrack ("midi", name);
        const auto clip = run ("clip.createMidi", {{"trackId", id}, {"start", 0}, {"length", 4}}).at ("clip").at ("id");
        json list = json::array();
        for (const auto& note : notes)
            list.push_back (
                {{"pitch", note.pitch}, {"start", note.start}, {"length", note.length}, {"velocity", note.velocity}});
        run ("notes.add", {{"clipId", clip}, {"notes", list}});
        return id;
    }

    te::AudioTrack& track (const std::string& id)
    {
        auto* found = vibe::model::findAudioTrack (edit(), id);
        REQUIRE (found != nullptr);
        return *found;
    }

    /** A device of the catalogue or a plugin type of this file. */
    te::Plugin::Ptr makePlugin (const std::string& id)
    {
        const auto entry = vibe::plugins::findPlugin (testEngine.engine(), id);
        te::Plugin::Ptr plugin;
        if (entry && entry->vst3)
            plugin = vibe::model::createVst3Device (edit(), *entry->vst3);
        else if (entry)
            plugin = vibe::model::createBuiltinDevice (edit(), *vibe::model::findBuiltinDevice (id));
        else
            plugin = edit().getPluginCache().createNewPlugin (juce::String (id), {});
        REQUIRE (plugin != nullptr);
        return plugin;
    }

    te::Plugin& addPlugin (te::Track& to, const std::string& id)
    {
        te::Plugin::Ptr plugin;
        change (
            [&]
            {
                plugin = makePlugin (id);
                vibe::model::insertDevice (to, plugin, -1);
            });
        return *plugin;
    }

    /** To be called in a change. */
    void insertRack (te::AudioTrack& to)
    {
        to.pluginList.insertPlugin (makePlugin (vibe::audio::InstrumentRackPlugin::xmlTypeName), 0, nullptr);
    }
    void addRack (const std::string& trackId)
    {
        change ([&] { insertRack (track (trackId)); });
    }

    /** A layer with a fader and `devices`; `notes`: properties of a LayerNotes in front of them. */
    te::AudioTrack& addLayer (te::AudioTrack& parent, const std::string& name, const std::vector<std::string>& devices,
                              const std::vector<std::pair<const char*, int>>& notes = {})
    {
        te::AudioTrack* layer = nullptr;
        change ([&] { layer = &insertLayer (parent, name, devices, notes); });
        return *layer;
    }

    /** addLayer to be called in a change. */
    te::AudioTrack& insertLayer (te::AudioTrack& parent, const std::string& name,
                                 const std::vector<std::string>& devices,
                                 const std::vector<std::pair<const char*, int>>& notes = {})
    {
        juce::ValueTree state (te::IDs::TRACK);
        state.setProperty (te::IDs::name, juce::String (name), nullptr);
        if (!notes.empty())
        {
            juce::ValueTree plugin (te::IDs::PLUGIN);
            plugin.setProperty (te::IDs::type, LayerNotes::xmlTypeName, nullptr);
            for (const auto& [property, value] : notes)
                plugin.setProperty (property, value, nullptr);
            state.appendChild (plugin, nullptr);
        }
        state.appendChild (vibe::audio::TrackFaderPlugin::create(), nullptr);
        const auto inserted = edit().insertTrack (state, parent.state,
                                                  parent.state.getChild (parent.state.getNumChildren() - 1), nullptr);
        auto* layer = dynamic_cast<te::AudioTrack*> (inserted.get());
        REQUIRE (layer != nullptr);
        for (const auto& id : devices)
            vibe::model::insertDevice (*layer, makePlugin (id), -1);
        return *layer;
    }

    te::AudioTrack& addOutput (te::AudioTrack& parent, const std::string& name, int bus)
    {
        te::AudioTrack* layer = nullptr;
        change (
            [&]
            {
                layer = &insertLayer (parent, name, {});
                layer->state.setProperty (vibe::audio::outputBusProperty(), bus, &edit().getUndoManager());
            });
        return *layer;
    }

    juce::AudioBuffer<float> render (te::Edit& toRender, double beats = 4.0)
    {
        vibe::analysis::AnalysisRenderOptions options;
        const te::TimeRange range (te::TimePosition(),
                                   toRender.tempoSequence.toTime (te::BeatPosition::fromBeats (beats)));
        auto result = vibe::analysis::renderEditForAnalysis (toRender, range, options, true);
        INFO (result.message);
        REQUIRE (result.ok());
        return std::move (result.audio);
    }

    /** The full mix, as playback gives it (on a copy of the project). */
    juce::AudioBuffer<float> mix (double beats = 4.0)
    {
        auto result =
            vibe::analysis::renderForAnalysis (project(), vibe::analysis::AnalysisTarget::master(), 0.0, beats);
        INFO (result.message);
        REQUIRE (result.ok());
        return std::move (result.audio);
    }

    void setParameter (te::Plugin& plugin, const std::string& parameterId, double value)
    {
        run ("device.setParameter",
             {{"deviceId", plugin.itemID.toString().toStdString()}, {"parameterId", parameterId}, {"value", value}});
    }

private:
    static constexpr const char* changeCommand = "test.change";
    std::function<void()> pendingChange;
};

std::string idOf (const te::Track& track)
{
    return track.itemID.toString().toStdString();
}

te::Plugin* pluginOfType (te::Track& track, const juce::String& type)
{
    for (auto* plugin : track.pluginList)
        if (plugin->getPluginType() == type)
            return plugin;
    return nullptr;
}

/** A rack with two layers on one held C4: "Low" plays C4, "High" the same key as A5. Both are pure sines (0.5 peak). */
struct TwoTones : Fixture
{
    explicit TwoTones (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : Fixture (audioDevice)
    {
        scan (VIBE_TEST_PLUGINS_DIR);
        synth = pluginId ("VibeTestSynth");
        trackId = midiTrack ("Keys", {{60, 0.0, 4.0, 127}});
        addRack (trackId);
        lowId = idOf (addLayer (track (trackId), "Low", {synth}));
        highId = idOf (addLayer (track (trackId), "High", {synth}, {{"outputNote", 81}}));
    }

    te::AudioTrack& layer (const std::string& id)
    {
        auto* found = te::findAudioTrackForID (edit(), te::EditItemID::fromString (juce::String (id)));
        REQUIRE (found != nullptr);
        return *found;
    }
    te::AudioTrack& low() { return layer (lowId); }
    te::AudioTrack& high() { return layer (highId); }

    std::string synth, trackId, lowId, highId;
};

constexpr double silent = 1.0e-4;
} // namespace

// AC2 -----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-137 AC2 two instruments play one clip through separate chains into the track's effects", "[layers]")
{
    // The reference uses features that exist: each instrument on a track of its own with the same notes, and both in a
    // group with the track's effects (T-122).
    const std::vector<NoteSpec> notes{{48, 0.0, 1.0, 100}, {60, 0.51, 1.3, 127}, {67, 1.77, 0.4, 60}};
    juce::AudioBuffer<float> expected;
    {
        Fixture f;
        f.scan (VIBE_TEST_PLUGINS_DIR);
        const auto a = f.midiTrack ("A", notes);
        f.addPlugin (f.track (a), "synth");
        f.addPlugin (f.track (a), "chorus");
        const auto b = f.midiTrack ("B", notes);
        f.addPlugin (f.track (b), f.pluginId ("VibeTestSynth"));
        f.addPlugin (f.track (b), LateInverter::xmlTypeName);
        f.addPlugin (f.track (b), "filter");
        f.run ("mixer.setVolume", {{"trackId", b}, {"volumeDb", -5.0}});
        const auto group = f.run ("track.group", {{"trackIds", {a, b}}, {"name", "Both"}}).at ("group").at ("id");
        const auto device = f.run ("device.addEffect", {{"trackId", group}, {"pluginId", "compressor"}}).at ("device");
        f.run ("device.setParameter", {{"deviceId", device.at ("id")}, {"parameterId", "threshold"}, {"value", -30.0}});
        expected = f.mix();
    }

    Fixture f;
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto id = f.midiTrack ("Rack", notes);
    f.addRack (id);
    auto& a = f.addLayer (f.track (id), "A", {"synth", "chorus"});
    auto& b = f.addLayer (f.track (id), "B", {f.pluginId ("VibeTestSynth"), LateInverter::xmlTypeName, "filter"});
    f.setVolume (b, -5.0f);
    f.setParameter (f.addPlugin (f.track (id), "compressor"), "threshold", -30.0);

    const auto both = f.mix();
    CHECK (peakOf (both) > 0.1f);
    CHECK (maxDifference (both, expected) < 1.0e-6f);

    // Both are in it, and the compressor hears their sum: the mix is not the sum of each layer alone.
    f.setMuted (a, true);
    auto sum = f.mix();
    CHECK (peakOf (sum) > 0.05f);
    f.setMuted (a, false);
    f.setMuted (b, true);
    const auto onlyA = f.mix();
    CHECK (peakOf (onlyA) > 0.05f);
    for (int ch = 0; ch < 2; ++ch)
        sum.addFrom (ch, 0, onlyA, ch, 0, sum.getNumSamples());
    CHECK (maxDifference (both, sum) > 0.01f);
}

TEST_CASE ("T-137 AC2 layers are sample-aligned when one has an effect with latency", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto synth = f.pluginId ("VibeTestSynth");
    const auto id = f.midiTrack ("Rack", {{60, 0.33, 1.1, 127}, {67, 1.51, 0.7, 90}});
    f.addRack (id);
    f.addLayer (f.track (id), "Direct", {synth});
    auto& late = f.addLayer (f.track (id), "Late and inverted", {synth, LateInverter::xmlTypeName});

    // One sample of offset would leave C4 (262 Hz) at 0.5 * 2 pi * 262 / 48000 = 0.017.
    CHECK (peakOf (f.mix()) < 1.0e-6f);
    f.setMuted (late, true);
    CHECK (peakOf (f.mix()) == Approx (0.5f).margin (0.01));
}

// AC1: layers as tracks inside the track ------------------------------------------------------------------------------

TEST_CASE ("T-137 AC1 volume, pan, mute and solo of layers", "[layers]")
{
    TwoTones f;
    const auto otherId = f.midiTrack ("Other", {{45, 0.0, 4.0, 127}}); // A2
    f.addPlugin (f.track (otherId), f.synth);
    const auto a2 = 110.0;

    auto audio = f.mix();
    CHECK (toneAt (audio, c4) == Approx (0.5).margin (0.001));
    CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001));

    f.setVolume (f.low(), -6.0206f);
    f.setPan (f.high(), -1.0f);
    audio = f.mix();
    CHECK (toneAt (audio, c4) == Approx (0.25).margin (0.001));
    CHECK (toneAt (audio, a5, 0.1, 1) < silent);
    CHECK (toneAt (audio, a5, 0.1, 0) == Approx (0.5 * std::sqrt (2.0)).margin (0.001));

    // A layer's solo is about its rack; the other track plays on.
    f.setSolo (f.high(), true);
    audio = f.mix();
    CHECK (toneAt (audio, c4) < silent);
    CHECK (toneAt (audio, a5) > 0.5);
    CHECK (toneAt (audio, a2) == Approx (0.5).margin (0.001));
    f.setMuted (f.high(), true); // mute wins
    audio = f.mix();
    CHECK (toneAt (audio, a5) < silent);
    f.setMuted (f.high(), false);
    f.setSolo (f.high(), false);

    // Mute and solo of tracks include their layers.
    f.run ("track.setSolo", {{"trackId", f.trackId}, {"soloed", true}});
    audio = f.mix();
    CHECK (toneAt (audio, c4) > 0.2);
    CHECK (toneAt (audio, a5) > 0.5);
    CHECK (toneAt (audio, a2) < silent);
    f.run ("track.setSolo", {{"trackId", f.trackId}, {"soloed", false}});
    f.run ("track.setSolo", {{"trackId", otherId}, {"soloed", true}});
    audio = f.mix();
    CHECK (toneAt (audio, c4) < silent);
    CHECK (toneAt (audio, a2) > 0.4);
    f.run ("track.setSolo", {{"trackId", otherId}, {"soloed", false}});
    f.run ("track.setMute", {{"trackId", f.trackId}, {"muted", true}});
    CHECK (toneAt (f.mix(), a5) < silent);
}

TEST_CASE ("T-137 AC1 a layer sends to a return track", "[layers]")
{
    TwoTones f;
    const auto returnId = f.createTrack ("return", "Return");
    f.change ([&] { vibe::model::addSend (f.low(), f.track (returnId), 0.0f, true); });
    f.setVolume (f.low(), -100.0f);
    auto audio = f.mix();
    CHECK (toneAt (audio, c4) == Approx (0.5).margin (0.001)); // only through the return
    CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001));

    CHECK (vibe::model::sendList (f.low()).size() == 1);
    f.setMuted (f.low(), true); // silences the send too
    CHECK (toneAt (f.mix(), c4) < silent);
    f.setMuted (f.low(), false);
    f.run ("track.setMute", {{"trackId", f.trackId}, {"muted", true}}); // so does the mute of the track
    CHECK (toneAt (f.mix(), c4) < silent);
}

TEST_CASE ("T-137 AC1 automation targets of layers", "[layers]")
{
    TwoTones f;
    auto& gain = f.addPlugin (f.low(), f.pluginId ("VibeTestGain"));
    const auto gainId = gain.itemID.toString().toStdString();

    // The existing target ids and functions, with the layer as the channel.
    const auto volume = vibe::model::findAutomationTarget (f.edit(), &f.high(), "volume");
    REQUIRE (volume);
    f.change (
        [&]
        {
            vibe::model::replaceAutomationPoints (f.edit(), *volume, 0.0, 4.0,
                                                  {{0.0, -100.0, 0.0}, {2.0, -100.0, 0.0}, {2.0, 0.0, 0.0}});
        });
    auto targets = vibe::model::automationTargets (f.edit(), &f.low());
    const auto parameter = std::find_if (targets.begin(), targets.end(),
                                         [&] (const auto& target) { return target.name == "VibeTestGain: Gain"; });
    REQUIRE (parameter != targets.end());
    CHECK (parameter->id.starts_with ("device:" + gainId + ":"));
    // 0..1 = -60..+12 dB
    f.change (
        [&]
        {
            vibe::model::replaceAutomationPoints (f.edit(), *parameter, 0.0, 4.0,
                                                  {{0.0, 60.0 / 72.0, 0.0}, {2.0, 60.0 / 72.0, 0.0}, {2.0, 0.0, 0.0}});
        });

    const auto audio = f.mix();
    CHECK (toneAt (audio, a5, 0.5) < silent);
    CHECK (toneAt (audio, a5, 1.5) == Approx (0.5).margin (0.005));
    CHECK (toneAt (audio, c4, 0.5) == Approx (0.5).margin (0.005));
    CHECK (toneAt (audio, c4, 1.5) < 0.001);
    CHECK (vibe::model::automationSummary (f.edit(), &f.low()).size() == 1);
}

TEST_CASE ("T-137 AC1 an instrument moved into a layer keeps its id, automation and sound", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto id = f.midiTrack ("Keys", {{60, 0.0, 4.0, 127}});
    f.addPlugin (f.track (id), "synth");
    f.addPlugin (f.track (id), "reverb");
    const auto synthId = vibe::model::findInstrument (f.track (id))->itemID.toString().toStdString();
    f.run ("automation.setPoints", {{"trackId", id},
                                    {"target", "device:" + synthId + ":level"},
                                    {"points", {{{"beat", 0}, {"value", 0.2}}, {{"beat", 4}, {"value", 0.9}}}}});
    const auto before = f.mix();
    REQUIRE (peakOf (before) > 0.05f);

    te::EditItemID layerId;
    f.change (
        [&]
        {
            auto& layer = f.insertLayer (f.track (id), "Synth", {});
            layerId = layer.itemID;
            const te::Plugin::Ptr synth = vibe::model::findInstrument (f.track (id));
            synth->removeFromParent();
            vibe::model::insertDevice (layer, synth, 0);
            f.insertRack (f.track (id));
        });
    auto* const layer = te::findAudioTrackForID (f.edit(), layerId);
    REQUIRE (layer != nullptr);

    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
    CHECK (vibe::model::findAutomationTarget (f.edit(), layer, "device:" + synthId + ":level"));
    CHECK (vibe::model::automationSummary (f.edit(), layer).size() == 1);

    f.run ("edit.undo");
    CHECK (te::findTrackForID (f.edit(), layerId) == nullptr);
    CHECK (vibe::model::findInstrument (f.track (id))->itemID.toString().toStdString() == synthId);
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
    f.run ("edit.redo");
    CHECK (te::findTrackForID (f.edit(), layerId) != nullptr);
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
}

TEST_CASE ("T-137 AC1 key ranges, velocity ranges, fixed notes and choke work as a plugin of the layer", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto synth = f.pluginId ("VibeTestSynth");
    // Beat 0: C2 (bass half), beat 1: C4 soft, beat 2: C4 loud, beat 3: D4 chokes the loud layer.
    const auto id =
        f.midiTrack ("Keys", {{36, 0.0, 0.9, 127}, {60, 1.0, 0.9, 40}, {60, 2.0, 2.0, 120}, {62, 3.0, 0.9, 1}});
    f.addRack (id);
    f.addLayer (f.track (id), "Bass", {synth}, {{"highKey", 47}});
    f.addLayer (f.track (id), "Soft", {synth},
                {{"lowKey", 60}, {"highKey", 60}, {"highVelocity", 80}, {"outputNote", 69}});
    f.addLayer (f.track (id), "Loud", {synth},
                {{"lowKey", 60}, {"highKey", 60}, {"lowVelocity", 81}, {"outputNote", 81}, {"chokedBy", 62}});

    const auto audio = f.mix();
    const auto c2 = c4 / 4.0;
    CHECK (toneAt (audio, c2, 0.1) > 0.4);
    CHECK (toneAt (audio, 440.0, 0.1) < silent);
    CHECK (toneAt (audio, 440.0, 0.6) > 0.1);
    CHECK (toneAt (audio, a5, 0.6) < silent);
    CHECK (toneAt (audio, 440.0, 1.1) < silent);
    CHECK (toneAt (audio, a5, 1.1) > 0.4);
    CHECK (peakOf (audio, 1.501, 2.0) < 1.0e-6f); // choked although the key is held to beat 4
}

TEST_CASE ("T-137 AC1 the drum synth ends its sound on the choke message", "[layers]")
{
    Fixture f;
    const auto id = f.midiTrack ("Drums", {{49, 0.0, 0.1, 127}, {42, 1.0, 0.1, 127}}); // cymbal, then the choking key
    f.addRack (id);
    f.addLayer (f.track (id), "Cymbal", {"drumSynth"}, {{"lowKey", 49}, {"highKey", 49}, {"chokedBy", 42}});
    const auto audio = f.mix();
    CHECK (peakOf (audio, 0.45, 0.5) > 0.001f);
    CHECK (peakOf (audio, 0.51, 2.0) < 1.0e-6f);
}

TEST_CASE ("T-137 AC1 layer meters and live notes in the running graph", "[layers][realtime]")
{
    TwoTones f (vibe::AudioDeviceMode::nullRealtime);
    pumpMessageLoop (100); // the MIDI device-list update after start-up
    f.setVolume (f.low(), -20.0f);
    f.run ("transport.play");
    float low = 0.0f, high = 0.0f;
    for (int i = 0; i < 100 && (low < 0.02f || high < 0.2f); ++i)
    {
        pumpMessageLoop (20);
        low = std::max (low, vibe::model::findFader (f.low())->meter().read().peak[0]);
        high = std::max (high, vibe::model::findFader (f.high())->meter().read().peak[0]);
    }
    f.run ("transport.stop");
    CHECK (low == Approx (0.05f).margin (0.005));
    CHECK (high == Approx (0.5f).margin (0.02));

    // Live notes enter in front of the instrument, so they reach what the instrument feeds.
    f.scan (VIBE_TEST_OUTPUTS_PLUGINS_DIR);
    const auto id = f.createTrack ("midi", "Drums");
    f.addPlugin (f.track (id), f.pluginId ("VibeTestOutputs"));
    auto& kick = f.addOutput (f.track (id), "Kick", 0);
    auto& snare = f.addOutput (f.track (id), "Snare", 1);
    pumpMessageLoop (200);
    f.run ("track.noteOn", {{"trackId", id}, {"pitch", 62}, {"velocity", 127}});
    float kickPeak = 0.0f, snarePeak = 0.0f;
    for (int i = 0; i < 100 && snarePeak < 0.2f; ++i)
    {
        pumpMessageLoop (20);
        kickPeak = std::max (kickPeak, vibe::model::findFader (kick)->meter().read().peak[0]);
        snarePeak = std::max (snarePeak, vibe::model::findFader (snare)->meter().read().peak[0]);
    }
    f.run ("track.noteOff", {{"trackId", id}, {"pitch", 62}});
    CHECK (snarePeak == Approx (0.5f).margin (0.02));
    CHECK (kickPeak < 1.0e-6f);
}

TEST_CASE ("T-137 AC1 undo, save and open of layers; they are not tracks for the commands", "[layers]")
{
    TwoTones f;
    auto& synthPlugin = *vibe::model::findInstrument (f.low());
    if (auto* external = dynamic_cast<te::ExternalPlugin*> (&synthPlugin))
        external->getAudioPluginInstance()->setCurrentProgram (1); // "Quiet": 0.125, only in the plugin's own state
    f.setSolo (f.high(), true);
    f.setSolo (f.high(), false);
    const auto before = f.mix();
    CHECK (toneAt (before, c4) == Approx (0.125).margin (0.002));

    const auto listed = f.run ("project.get");
    CHECK (listed.at ("tracks").size() == 1);
    CHECK (listed.dump().find ("\"High\"") == std::string::npos);

    f.change ([&] { f.edit().deleteTrack (&f.high()); });
    CHECK (toneAt (f.mix(), a5) < silent);
    f.run ("edit.undo");
    CHECK (toneAt (f.mix(), a5) == Approx (0.5).margin (0.001));

    const auto folder = f.testEngine.tempDir().file ("Rack.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.new");
    f.run ("project.open", {{"path", folder}});
    CHECK (f.low().getName() == "Low");
    CHECK (f.high().getParentTrack() == &f.track (f.trackId));
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
}

TEST_CASE ("T-137 AC1 one layer alone for the analysis", "[layers]")
{
    TwoTones f;
    f.setParameter (f.addPlugin (f.track (f.trackId), "compressor"), "threshold", -60.0);
    f.run ("mixer.setVolume", {{"trackId", f.trackId}, {"volumeDb", -20.0}});

    // What T-143 adds to the render copy (AnalysisRender.cpp): the track with only this layer, without its own effects
    // and fader.
    const auto full = vibe::analysis::createTracksEdit (f.project(), {f.trackId});
    auto state = full->state.createCopy();
    auto trackState = state.getChildWithName (te::IDs::TRACK);
    for (int i = trackState.getNumChildren(); --i >= 0;)
    {
        const auto child = trackState.getChild (i);
        const auto isRack = child[te::IDs::type].toString() == vibe::audio::InstrumentRackPlugin::xmlTypeName;
        if ((child.hasType (te::IDs::PLUGIN) && !isRack) ||
            (child.hasType (te::IDs::TRACK) && child[te::IDs::id].toString() != juce::String (f.highId)))
            trackState.removeChild (i, nullptr);
    }
    te::Edit::Options options{f.testEngine.engine(), state, te::ProjectItemID::createNewID (0)};
    options.role = te::Edit::forRendering;
    const auto alone = te::Edit::createEdit (std::move (options));
    const auto audio = f.render (*alone);
    CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001));
    CHECK (toneAt (audio, c4) < silent);
}

TEST_CASE ("T-137 AC1 track.duplicate copies the layers with new ids", "[layers]")
{
    TwoTones f;
    const auto copyId = f.run ("track.duplicate", {{"trackIds", {f.trackId}}}).at ("tracks").at (0).at ("id");
    const auto layers = vibe::audio::instrumentLayers (f.track (copyId));
    REQUIRE (layers.size() == 2);
    CHECK (idOf (*layers[0]) != f.lowId);
    CHECK (layers[1]->getName() == "High");
    CHECK (toneAt (f.mix(), a5) == Approx (1.0).margin (0.002));
    f.setMuted (*layers[1], true);
    const auto audio = f.mix();
    CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001)); // the original still plays
    CHECK (toneAt (audio, c4) == Approx (1.0).margin (0.002));
}

TEST_CASE ("T-137 AC1 the outputs of a VST3 instrument as layers", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_OUTPUTS_PLUGINS_DIR);
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto id = f.midiTrack ("Drums", {{60, 0.0, 4.0, 127}, {86, 0.0, 4.0, 127}});
    auto& plugin = f.addPlugin (f.track (id), f.pluginId ("VibeTestOutputs"));
    const auto d6 = 1174.6590717;

    // Today: only the first output is heard.
    auto audio = f.mix();
    CHECK (toneAt (audio, c4) == Approx (0.5).margin (0.001));
    CHECK (toneAt (audio, d6) < 0.001);

    auto* instance = dynamic_cast<te::ExternalPlugin&> (plugin).getAudioPluginInstance();
    REQUIRE (instance->getBusCount (false) == 5);
    CHECK (instance->getBus (false, 0)->getName() == "Kick");
    CHECK (instance->getBus (false, 1)->getName() == "Snare");

    auto& kick = f.addOutput (f.track (id), "Kick", 0);
    auto& snare = f.addOutput (f.track (id), "Snare", 1);
    audio = f.mix();
    CHECK (toneAt (audio, c4) == Approx (0.5).margin (0.001));
    CHECK (toneAt (audio, d6) == Approx (0.5).margin (0.001));

    f.addPlugin (snare, LateInverter::xmlTypeName);
    f.setVolume (snare, -20.0f);
    f.setPan (snare, 1.0f);
    audio = f.mix();
    CHECK (toneAt (audio, c4) == Approx (0.5).margin (0.001));
    CHECK (toneAt (audio, d6, 0.1, 0) < 0.001);
    CHECK (toneAt (audio, d6, 0.1, 1) == Approx (0.05 * std::sqrt (2.0)).margin (0.001));

    // An output without a layer is not heard; one that the plugin does not have is silent.
    f.change ([&] { vibe::model::deleteTrack (f.edit(), kick); });
    CHECK (toneAt (f.mix(), c4) < 0.001);
    f.addOutput (f.track (id), "Gone", 7);
    CHECK (toneAt (f.mix(), c4) < 0.001);
}

TEST_CASE ("T-137 AC1 a mono output plays on both sides, and outputs that are off by default are there", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_OUTPUTS_PLUGINS_DIR);
    const auto e4 = 329.6275569, f5 = 698.4564629;
    const auto id = f.midiTrack ("Drums", {{64, 0.0, 4.0, 127}, {77, 0.0, 4.0, 127}});
    auto& plugin = f.addPlugin (f.track (id), f.pluginId ("VibeTestOutputs"));

    auto* instance = dynamic_cast<te::ExternalPlugin&> (plugin).getAudioPluginInstance();
    REQUIRE (instance->getBusCount (false) == 5);
    CHECK (instance->getChannelCountOfBus (false, 3) == 1);
    CHECK_FALSE (instance->getBus (false, 4)->isEnabledByDefault());
    CHECK (instance->getChannelCountOfBus (false, 4) == 2); // Tracktion has switched it on

    auto& rim = f.addOutput (f.track (id), "Rim", 3);
    auto audio = f.mix();
    for (int channel = 0; channel < 2; ++channel)
    {
        CHECK (toneAt (audio, e4, 0.1, channel) == Approx (0.5).margin (0.001));
        CHECK (toneAt (audio, f5, 0.1, channel) < silent); // the bus behind the mono one
    }

    f.addOutput (f.track (id), "Ride", 4);
    f.setMuted (rim, true);
    audio = f.mix();
    for (int channel = 0; channel < 2; ++channel)
    {
        CHECK (toneAt (audio, e4, 0.1, channel) < silent);
        CHECK (toneAt (audio, f5, 0.1, channel) == Approx (0.5).margin (0.001));
    }
}

TEST_CASE ("T-137 AC1 a rack layer whose plugin has separate outputs", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_OUTPUTS_PLUGINS_DIR);
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto d6 = 1174.6590717;
    const auto id = f.midiTrack ("Drums", {{60, 0.0, 4.0, 127}, {86, 0.0, 4.0, 127}});
    f.addPlugin (f.track (id), f.pluginId ("VibeTestOutputs"));
    auto& kick = f.addOutput (f.track (id), "Kick", 0);
    auto& snare = f.addOutput (f.track (id), "Snare", 1);
    f.addPlugin (snare, LateInverter::xmlTypeName);
    f.setVolume (snare, -6.0206f);
    const auto before = f.mix();
    REQUIRE (toneAt (before, c4) == Approx (0.5).margin (0.001));
    REQUIRE (toneAt (before, d6) == Approx (0.25).margin (0.001));

    // The track's instrument becomes the first layer of a rack and takes its output channels along.
    const auto snareId = snare.itemID;
    te::EditItemID layerId;
    f.change (
        [&]
        {
            const std::array<te::Track::Ptr, 2> outputs{&kick, &snare}; // kept alive while they are out of the tree
            const te::Plugin::Ptr plugin = vibe::model::findInstrument (f.track (id));
            auto& layer = f.insertLayer (f.track (id), "Kit", {});
            layerId = layer.itemID;
            plugin->removeFromParent();
            vibe::model::insertDevice (layer, plugin, 0);
            auto* undo = &f.edit().getUndoManager();
            for (const auto& output : outputs)
            {
                f.track (id).state.removeChild (output->state, undo);
                layer.state.appendChild (output->state, undo);
            }
            f.insertRack (f.track (id));
        });
    const auto channel = [&f] (te::EditItemID wanted) -> te::AudioTrack&
    {
        auto* found = te::findAudioTrackForID (f.edit(), wanted);
        REQUIRE (found != nullptr);
        return *found;
    };
    CHECK (vibe::audio::instrumentLayers (f.track (id)).size() == 1);
    CHECK (vibe::audio::instrumentLayers (channel (layerId)).size() == 2);
    CHECK (f.run ("project.get").at ("tracks").size() == 1);
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
    f.run ("edit.undo");
    CHECK (vibe::audio::instrumentLayers (f.track (id)).size() == 2);
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
    f.run ("edit.redo");
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);

    // Next to a layer of another kind: the outputs' solo is among themselves, the layer's fader and mute take them all.
    f.addLayer (f.track (id), "Tone", {f.pluginId ("VibeTestSynth")},
                {{"lowKey", 60}, {"highKey", 60}, {"outputNote", 81}});
    f.setSolo (channel (snareId), true);
    f.setVolume (channel (layerId), -6.0206f);
    auto audio = f.mix();
    CHECK (toneAt (audio, c4) < 0.001);
    CHECK (toneAt (audio, d6) == Approx (0.125).margin (0.001));
    CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001));
    f.setMuted (channel (layerId), true);
    audio = f.mix();
    CHECK (toneAt (audio, d6) < 0.001);
    CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001));
    f.setMuted (channel (layerId), false);

    const auto saved = f.mix();
    const auto folder = f.testEngine.tempDir().file ("Nested.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.new");
    f.run ("project.open", {{"path", folder}});
    CHECK (maxDifference (f.mix(), saved) < 1.0e-6f);

    const auto copyId = f.run ("track.duplicate", {{"trackIds", {id}}}).at ("tracks").at (0).at ("id");
    const auto copies = vibe::audio::instrumentLayers (f.track (copyId));
    REQUIRE (copies.size() == 2);
    REQUIRE (vibe::audio::instrumentLayers (*copies[0]).size() == 2);
    CHECK (vibe::audio::instrumentLayers (*copies[0])[1]->itemID != snareId);
    CHECK (toneAt (f.mix(), d6) == Approx (0.25).margin (0.002));
}

TEST_CASE ("T-137 AC1 a layer as the source of a sidechain", "[layers]")
{
    TwoTones f;
    const auto otherId = f.midiTrack ("Bass", {{45, 0.0, 4.0, 127}});
    f.addPlugin (f.track (otherId), f.synth);
    const auto a2 = 110.0;
    const auto listen = [&f] (te::Track& to)
    {
        auto& device = f.addPlugin (to, SidechainListener::xmlTypeName);
        f.change (
            [&]
            {
                f.high().itemID.setProperty (device.state, te::IDs::sidechainSourceID, &f.edit().getUndoManager());
                device.guessSidechainRouting();
            });
    };

    SECTION ("for a device on another track")
    {
        listen (f.track (otherId));
        const auto audio = f.mix();
        CHECK (toneAt (audio, a2) < silent);
        CHECK (toneAt (audio, c4) == Approx (0.5).margin (0.001));
        CHECK (toneAt (audio, a5) == Approx (1.0).margin (0.002));
    }
    SECTION ("for a device in the layer next to it")
    {
        listen (f.low());
        const auto audio = f.mix();
        CHECK (toneAt (audio, c4) < silent);
        CHECK (toneAt (audio, a5) == Approx (1.0).margin (0.002));
    }
    SECTION ("for a device of its own track, which is no loop")
    {
        listen (f.track (f.trackId));
        const auto audio = f.mix();
        CHECK (toneAt (audio, c4) < silent);
        CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001));
    }
}

TEST_CASE ("T-137 AC1 a track with layers in groups", "[layers]")
{
    TwoTones f;
    const auto otherId = f.midiTrack ("Other", {{45, 0.0, 4.0, 127}});
    f.addPlugin (f.track (otherId), f.synth);
    const auto a2 = 110.0;
    const auto before = f.mix();

    const auto inner = f.run ("track.group", {{"trackIds", {f.trackId}}, {"name", "Inner"}}).at ("group").at ("id");
    const auto outer = f.run ("track.group", {{"trackIds", {inner}}, {"name", "Outer"}}).at ("group").at ("id");
    CHECK (f.run ("project.get").at ("tracks").size() == 4); // two groups, two tracks, no layers
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);

    f.run ("track.setMute", {{"trackId", outer}, {"muted", true}});
    auto audio = f.mix();
    CHECK (toneAt (audio, c4) < silent);
    CHECK (toneAt (audio, a5) < silent);
    CHECK (toneAt (audio, a2) == Approx (0.5).margin (0.001));
    f.run ("track.setMute", {{"trackId", outer}, {"muted", false}});

    f.run ("track.setSolo", {{"trackId", outer}, {"soloed", true}});
    f.setSolo (f.high(), true);
    audio = f.mix();
    CHECK (toneAt (audio, c4) < silent);
    CHECK (toneAt (audio, a5) == Approx (0.5).margin (0.001));
    CHECK (toneAt (audio, a2) < silent);
    f.setSolo (f.high(), false);
    f.run ("track.setSolo", {{"trackId", outer}, {"soloed", false}});

    f.run ("track.duplicate", {{"trackIds", {outer}}});
    CHECK (toneAt (f.mix(), a5) == Approx (1.0).margin (0.002));
    f.run ("edit.undo");
    f.run ("track.ungroup", {{"trackId", outer}});
    f.run ("track.ungroup", {{"trackId", inner}});
    CHECK (vibe::audio::instrumentLayers (f.track (f.trackId)).size() == 2);
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
    f.run ("edit.undo");
    f.run ("edit.undo");
    CHECK (vibe::model::parentGroup (f.track (f.trackId)) != nullptr);
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
}

TEST_CASE ("T-137 AC1 the track's effects get every note once", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto id = f.midiTrack ("Keys", {{60, 0.0, 4.0, 127}});
    f.addRack (id);
    f.addLayer (f.track (id), "A", {"synth"});
    f.addLayer (f.track (id), "B", {"synth"});

    f.testEngine.engine().getPluginManager().createBuiltInType<NoteCounter>();
    f.addPlugin (f.track (id), NoteCounter::xmlTypeName);
    NoteCounter::count() = 0;
    CHECK (peakOf (f.mix()) > 0.05f);
    CHECK (NoteCounter::count() == 1);
}

// AC1: the alternative, Tracktion's RackType --------------------------------------------------------------------------

namespace
{
/** Puts `chains` of plugins side by side into a new RackType, each from the MIDI input to the outputs. */
te::RackType::Ptr makeRackType (te::Edit& edit, const std::vector<std::vector<te::Plugin::Ptr>>& chains)
{
    auto rack = edit.getRackList().addNewRack();
    REQUIRE (rack != nullptr);
    for (const auto& chain : chains)
    {
        te::EditItemID previous;
        for (const auto& plugin : chain)
        {
            REQUIRE (rack->addPlugin (plugin, {0.5f, 0.5f}, false));
            CHECK (rack->addConnection (previous, 0, plugin->itemID, 0)); // MIDI
            if (previous.isValid())
                for (int pin = 1; pin <= 2; ++pin)
                    CHECK (rack->addConnection (previous, pin, plugin->itemID, pin));
            previous = plugin->itemID;
        }
        for (int pin = 1; pin <= 2; ++pin)
            CHECK (rack->addConnection (previous, pin, {}, pin));
    }
    return rack;
}

void insertRackInstance (te::AudioTrack& track, te::RackType& rack)
{
    track.pluginList.insertPlugin (te::RackInstance::create (rack), 0);
}
} // namespace

TEST_CASE ("T-137 AC1 RackType: the same signal path works, sends, nesting and ownership do not", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto synth = f.pluginId ("VibeTestSynth");
    const auto id = f.midiTrack ("Rack");
    te::Plugin::Ptr direct;
    te::RackType::Ptr rack;
    f.change (
        [&]
        {
            direct = f.makePlugin (synth);
            rack =
                makeRackType (f.edit(), {{direct}, {f.makePlugin (synth), f.makePlugin (LateInverter::xmlTypeName)}});
            insertRackInstance (f.track (id), *rack);
        });

    // Layers and latency compensation: as good as the decision.
    CHECK (peakOf (f.mix()) < 1.0e-6f);

    // Sends and racks cannot be in a rack.
    f.change (
        [&]
        {
            auto& cache = f.edit().getPluginCache();
            CHECK_FALSE (te::RackType::isPluginAllowed (cache.createNewPlugin (te::AuxSendPlugin::create())));
            CHECK_FALSE (te::RackType::isPluginAllowed (cache.createNewPlugin (te::RackInstance::create (*rack))));
        });

    // The plugins belong to no track: Tracktion says they are the master's, and Vibe's commands do not find them.
    CHECK (direct->getOwnerTrack() == nullptr);
    CHECK (direct->getOwnerList() == &f.edit().getMasterPluginList());
    CHECK_FALSE (vibe::model::findDevice (f.edit(), direct->itemID.toString().toStdString()));

    // The rack's content is outside the track's state, so a copy of the track shares it ...
    CHECK_FALSE (direct->state.isAChildOf (f.track (id).state));
    const auto copyId = f.run ("track.duplicate", {{"trackIds", {id}}}).at ("tracks").at (0).at ("id");
    auto* const original = dynamic_cast<te::RackInstance*> (pluginOfType (f.track (id), te::RackInstance::xmlTypeName));
    auto* const copy = dynamic_cast<te::RackInstance*> (pluginOfType (f.track (copyId), te::RackInstance::xmlTypeName));
    REQUIRE (original != nullptr);
    REQUIRE (copy != nullptr);
    CHECK (original->type.get() == copy->type.get());
    // ... and stays behind when the tracks are deleted.
    f.run ("track.delete", {{"trackId", id}});
    f.run ("track.delete", {{"trackId", copyId}});
    CHECK (f.edit().getRackList().size() == 1);
}

TEST_CASE ("T-137 AC1 RackType: undo, save and open, and one layer alone for the analysis", "[layers]")
{
    Fixture f;
    f.scan (VIBE_TEST_PLUGINS_DIR);
    const auto id = f.midiTrack ("Rack");
    const auto empty = f.mix();
    std::string highId;
    f.change (
        [&]
        {
            const auto high = f.makePlugin (f.pluginId ("VibeTestSynth"));
            highId = high->itemID.toString().toStdString();
            insertRackInstance (f.track (id), *makeRackType (f.edit(), {{f.makePlugin ("synth")}, {high}}));
        });
    const auto before = f.mix();
    const auto tone = toneAt (before, c4);
    REQUIRE (tone > 0.5);

    f.run ("edit.undo");
    CHECK (maxDifference (f.mix(), empty) < 1.0e-6f);
    f.run ("edit.redo");
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);

    // One layer alone: in the render copy, the connections of the others go.
    const auto full = vibe::analysis::createTracksEdit (f.project(), {id});
    auto state = full->state.createCopy();
    auto rack = state.getChildWithName (te::IDs::RACKS).getChild (0);
    REQUIRE (rack.isValid());
    for (int i = rack.getNumChildren(); --i >= 0;)
        if (const auto child = rack.getChild (i); child.hasType (te::IDs::CONNECTION) &&
                                                  child[te::IDs::src].toString() != juce::String (highId) &&
                                                  child[te::IDs::dst].toString() != juce::String (highId))
            rack.removeChild (i, nullptr);
    te::Edit::Options options{f.testEngine.engine(), state, te::ProjectItemID::createNewID (0)};
    options.role = te::Edit::forRendering;
    const auto alone = te::Edit::createEdit (std::move (options));
    CHECK (toneAt (f.render (*alone), c4) == Approx (0.5).margin (0.001));

    const auto folder = f.testEngine.tempDir().file ("RackType.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.new");
    f.run ("project.open", {{"path", folder}});
    CHECK (maxDifference (f.mix(), before) < 1.0e-6f);
}

// Cost ----------------------------------------------------------------------------------------------------------------

TEST_CASE ("T-137 cost of 16 to 128 layers against tracks and a RackType", "[.][t137-benchmark]")
{
    using Clock = std::chrono::steady_clock;
    enum class Way
    {
        tracks,
        layers,
        rackType
    };
    const auto measure = [] (Way way, int count, const char* name)
    {
        Fixture f;
        std::vector<NoteSpec> notes;
        for (int i = 0; i < 16; ++i)
            notes.push_back ({48 + i, i * 0.25, 0.2, 100});
        if (way == Way::tracks)
        {
            for (int i = 0; i < count; ++i)
            {
                const auto id = f.midiTrack ("T" + std::to_string (i), notes);
                f.addPlugin (f.track (id), "synth");
                f.addPlugin (f.track (id), "eq");
            }
        }
        else
        {
            const auto id = f.midiTrack ("Rack", notes);
            if (way == Way::layers)
            {
                f.addRack (id);
                for (int i = 0; i < count; ++i)
                    f.addLayer (f.track (id), "L" + std::to_string (i), {"synth", "eq"});
            }
            else
            {
                f.change (
                    [&]
                    {
                        std::vector<std::vector<te::Plugin::Ptr>> chains;
                        for (int i = 0; i < count; ++i)
                            chains.push_back (
                                {f.makePlugin ("synth"), f.makePlugin ("eq"),
                                 f.edit().getPluginCache().createNewPlugin (te::VolumeAndPanPlugin::create())});
                        insertRackInstance (f.track (id), *makeRackType (f.edit(), chains));
                    });
            }
        }
        const auto time = [&f] (double beats)
        {
            const auto start = Clock::now();
            f.render (f.edit(), beats);
            return std::chrono::duration<double, std::milli> (Clock::now() - start).count();
        };
        time (0.01);
        double shortest = 1.0e9, longest = 1.0e9;
        for (int i = 0; i < 3; ++i)
        {
            shortest = std::min (shortest, time (0.01));
            longest = std::min (longest, time (60.0));
        }
        std::cout << "T-137 BENCHMARK " << name << " count=" << count << " graph+setup=" << shortest
                  << " ms, 30 s of audio=" << longest - shortest << " ms" << std::endl;
        CHECK (longest > 0.0);
    };
    for (const auto count : {16, 64, 128})
    {
        measure (Way::layers, count, "layers");
        measure (Way::rackType, count, "RackType");
        measure (Way::tracks, count, "tracks");
    }
}

TEST_CASE ("T-137 cost of separate outputs inside rack layers", "[.][t137-benchmark]")
{
    using Clock = std::chrono::steady_clock;
    const auto measure = [] (int layers, int outputs)
    {
        Fixture f;
        f.scan (VIBE_TEST_OUTPUTS_PLUGINS_DIR);
        const auto plugin = f.pluginId ("VibeTestOutputs");
        const auto id = f.midiTrack ("Rack", {{60, 0.0, 4.0, 100}});
        f.addRack (id);
        for (int i = 0; i < layers; ++i)
        {
            auto& layer = f.addLayer (f.track (id), "L" + std::to_string (i), {plugin});
            for (int bus = 0; bus < outputs; ++bus)
                f.addOutput (layer, "O" + std::to_string (bus), bus);
        }
        const auto time = [&f] (double beats)
        {
            const auto start = Clock::now();
            f.render (f.edit(), beats);
            return std::chrono::duration<double, std::milli> (Clock::now() - start).count();
        };
        time (0.01);
        double shortest = 1.0e9, longest = 1.0e9;
        for (int i = 0; i < 3; ++i)
        {
            shortest = std::min (shortest, time (0.01));
            longest = std::min (longest, time (60.0));
        }
        std::cout << "T-137 BENCHMARK layers=" << layers << " outputs each=" << outputs << " graph+setup=" << shortest
                  << " ms, 30 s of audio=" << longest - shortest << " ms" << std::endl;
        CHECK (longest > 0.0);
    };
    for (const auto layers : {8, 32})
        for (const auto outputs : {0, 5})
            measure (layers, outputs);
}
