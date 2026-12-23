// T-040: device chain commands (device.addInstrument with any catalogue instrument, device.addEffect,
// device.remove, device.move, device.setBypass) with the built-in synth and the test VST3 plugins.
// AC1: each command changes project.get as specified (one test per command).
// AC2: each command is undoable.
// AC3: a MIDI track with VibeTestSynth + VibeTestGain renders a golden; with the gain bypassed it renders the
//      VibeTestSynth golden (golden test).
// AC4: adding an effect id as instrument, or an unknown id, returns invalid_params.
// Review (attempt 2): project.save after playback / render / open with VST3 devices; device.remove keeps the
// plugin state for undo.
//
// VST3 plugins come from the scanned catalogue (plugins.scan of the test plugin folder, with vibe-engine as the
// scanner child, as in PluginCatalogueTests).

#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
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

CommandResult callExpectingError (CommandDispatcher& dispatcher, std::string_view method, const json& params,
                                  ErrorCode expected)
{
    auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    return result;
}

std::string errorPath (const CommandResult& result)
{
    return result.error().data.at ("path").get<std::string>();
}

std::string createTrack (CommandDispatcher& dispatcher, const std::string& kind, const std::string& name)
{
    return call (dispatcher, "track.create", {{"kind", kind}, {"name", name}})
        .at ("track")
        .at ("id")
        .get<std::string>();
}

/** The catalogue id of the plugin named `name` in plugins.list. */
std::string catalogueId (CommandDispatcher& dispatcher, const std::string& name)
{
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    for (const auto& plugin : plugins)
        if (plugin.at ("name") == name)
            return plugin.at ("id").get<std::string>();
    FAIL ("plugin " << name << " is not in plugins.list");
    return {};
}

/** Project with a MIDI track "Keys" and an audio track "Vox"; the test VST3 plugins scanned into the catalogue. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string midi;
    std::string audio;
    std::string testSynth; // VibeTestSynth catalogue id
    std::string testGain;  // VibeTestGain catalogue id

    explicit Fixture (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : testEngine (audioDevice)
    {
        const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        REQUIRE (engineExe.existsAsFile());
        dispatcher.context().pluginScanner().workerExecutable = engineExe;
        const auto scanned = call (dispatcher, "plugins.scan",
                                   {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
        REQUIRE (scanned.at ("failed") == json::array());
        testSynth = catalogueId (dispatcher, "VibeTestSynth");
        testGain = catalogueId (dispatcher, "VibeTestGain");

        call (dispatcher, "project.new");
        midi = createTrack (dispatcher, "midi", "Keys");
        audio = createTrack (dispatcher, "audio", "Vox");
        pumpMessageLoop();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    json project() { return call (dispatcher, "project.get"); }

    json devices (const std::string& trackId)
    {
        const auto tracks = project().at ("tracks");
        for (const auto& track : tracks)
            if (track.at ("id") == trackId)
                return track.at ("devices");
        FAIL ("no track " << trackId);
        return {};
    }

    /** Ids of the track's devices in chain order. */
    std::vector<std::string> deviceIds (const std::string& trackId)
    {
        std::vector<std::string> ids;
        for (const auto& device : devices (trackId))
            ids.push_back (device.at ("id").get<std::string>());
        return ids;
    }

    json addInstrument (const std::string& trackId, const std::string& pluginId)
    {
        auto device =
            call (dispatcher, "device.addInstrument", {{"trackId", trackId}, {"pluginId", pluginId}}).at ("device");
        pumpMessageLoop();
        return device;
    }

    json addEffect (const std::string& trackId, const std::string& pluginId, std::optional<int> index = {})
    {
        json params{{"trackId", trackId}, {"pluginId", pluginId}};
        if (index)
            params["index"] = *index;
        auto result = call (dispatcher, "device.addEffect", params);
        pumpMessageLoop();
        return result;
    }

    /** The track's fader is still the last plugin of its plugin list (ADR-057). */
    void checkFaderLast (const std::string& trackId)
    {
        auto* track = vibe::model::findTrack (edit(), trackId);
        REQUIRE (track != nullptr);
        const auto size = track->pluginList.size();
        REQUIRE (size > 0);
        CHECK (dynamic_cast<vibe::audio::TrackFaderPlugin*> (track->pluginList[size - 1]) != nullptr);
    }
};

json undo (CommandDispatcher& d, const std::string& description)
{
    const auto result = call (d, "edit.undo");
    pumpMessageLoop();
    CHECK (result == json ({{"applied", true}, {"description", description}}));
    return result;
}

void redo (CommandDispatcher& d)
{
    CHECK (call (d, "edit.redo").at ("applied") == true);
    pumpMessageLoop();
}

/** Golden render settings: 48 kHz, block size 512, 16-bit PCM. C4 for one beat (0.5 s at 120 BPM) and a 0.1 s
    tail (VibeTestSynth fades out over 10 ms). */
constexpr double renderRate = 48000.0;
constexpr double renderSeconds = 0.6;

juce::AudioBuffer<float> renderMaster (Fixture& f, const juce::File& file)
{
    vibe::RenderOptions options;
    options.sampleRate = renderRate;
    options.blockSize = 512;
    options.bitDepth = 16;

    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (renderSeconds));
    const auto render = vibe::renderToWav (f.edit(), range, file, options);
    INFO (render.error);
    REQUIRE (render.ok);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    REQUIRE (reader->numChannels == 2);
    REQUIRE (reader->lengthInSamples == static_cast<juce::int64> (std::llround (renderSeconds * renderRate)));

    juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

/** Both channels must be identical (centred mono source); the golden stores one channel (ADR-016). */
juce::File monoGoldenCandidate (const juce::AudioBuffer<float>& stereo, const juce::File& file)
{
    for (int i = 0; i < stereo.getNumSamples(); ++i)
    {
        if (!juce::exactlyEqual (stereo.getSample (0, i), stereo.getSample (1, i)))
        {
            INFO ("left and right differ at sample " << i);
            REQUIRE (false);
        }
    }

    juce::AudioBuffer<float> mono (1, stereo.getNumSamples());
    mono.copyFrom (0, 0, stereo, 0, 0, stereo.getNumSamples());
    REQUIRE (vibe::test::writeWav (file, mono, renderRate, 16));
    return file;
}

void checkGolden (const juce::File& rendered, const juce::String& goldenName)
{
    const auto result = vibe::test::compareWithGolden (rendered, goldenName);
    if (result.updated)
        WARN (result.message);
    INFO (result.message);
    CHECK (result.passed);
}

float peakOf (const juce::AudioBuffer<float>& buffer, int start, int end)
{
    float peak = 0.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        for (int i = start; i < end; ++i)
            peak = std::max (peak, std::abs (buffer.getSample (ch, i)));
    return peak;
}

/** A 1-beat clip on the MIDI track with C4, velocity 127, for its whole length. */
void addC4Clip (Fixture& f)
{
    const auto clip = call (f.dispatcher, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 1}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    call (f.dispatcher, "notes.add",
          {{"clipId", clip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 1}, {"velocity", 127}}}}});
    pumpMessageLoop();
}

/** Sets VibeTestGain's `gainDb` parameter directly on the hosted plugin, outside the command layer (as a change in
    the plugin's own UI would; device.setParameter is T-041). The range is -60..+12 dB, linear, so -6 dB is 0.75
    normalised. */
void setTestGainMinus6Db (Fixture& f, const std::string& deviceId)
{
    const auto location = vibe::model::findDevice (f.edit(), deviceId);
    REQUIRE (location.has_value());
    // Hosted VST3 parameters have numeric ids; find it by its name.
    tracktion::AutomatableParameter::Ptr parameter;
    for (auto* candidate : location->plugin->getAutomatableParameters())
        if (candidate->getParameterName() == "Gain")
            parameter = candidate;
    REQUIRE (parameter != nullptr);
    parameter->setParameter (0.75f, juce::sendNotificationSync);
    pumpMessageLoop();
}
} // namespace

TEST_CASE ("T-040 AC1 device.addInstrument accepts any instrument from plugins.list (built-in or VST3)",
           "[commands][devices][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;

    SECTION ("a VST3 instrument")
    {
        const auto result = call (d, "device.addInstrument", {{"trackId", f.midi}, {"pluginId", f.testSynth}});
        CHECK_FALSE (result.contains ("replacedDeviceId"));
        const auto device = result.at ("device");
        CHECK (device.at ("kind") == "vst3");
        CHECK (device.at ("pluginId") == f.testSynth);
        CHECK (device.at ("name") == "VibeTestSynth");
        CHECK (device.at ("bypassed") == false);
        CHECK_FALSE (device.at ("id").get<std::string>().empty());
        CHECK (f.devices (f.midi) == json::array ({device}));
        f.checkFaderLast (f.midi);
    }

    SECTION ("explicit kind vst3")
    {
        const auto device =
            call (d, "device.addInstrument", {{"trackId", f.midi}, {"kind", "vst3"}, {"pluginId", f.testSynth}})
                .at ("device");
        CHECK (f.devices (f.midi) == json::array ({device}));
    }

    SECTION ("the built-in synth is reported with bypassed false")
    {
        const auto device = f.addInstrument (f.midi, "synth");
        CHECK (device.at ("kind") == "builtin");
        CHECK (device.at ("pluginId") == "synth");
        CHECK (device.at ("bypassed") == false);
        CHECK (f.devices (f.midi) == json::array ({device}));
    }

    SECTION ("a VST3 instrument replaces the built-in synth in place, in front of the effects")
    {
        const auto builtin = f.addInstrument (f.midi, "synth");
        const auto effect = f.addEffect (f.midi, f.testGain).at ("device");
        const auto result = call (d, "device.addInstrument", {{"trackId", f.midi}, {"pluginId", f.testSynth}});
        CHECK (result.at ("replacedDeviceId") == builtin.at ("id"));
        CHECK (f.devices (f.midi) == json::array ({result.at ("device"), effect}));
        f.checkFaderLast (f.midi);
    }

    SECTION ("an instrument added after effects goes first")
    {
        const auto effect = f.addEffect (f.midi, f.testGain).at ("device");
        const auto instrument = f.addInstrument (f.midi, f.testSynth);
        CHECK (f.devices (f.midi) == json::array ({instrument, effect}));
    }

    SECTION ("VST3 devices keep id, order and bypass state across save and open")
    {
        f.addInstrument (f.midi, f.testSynth);
        const auto effect = f.addEffect (f.midi, f.testGain).at ("device");
        call (d, "device.setBypass", {{"deviceId", effect.at ("id")}, {"bypassed", true}});
        pumpMessageLoop();
        const auto before = f.project();

        vibe::test::TempDir dir;
        const auto path = dir.file ("vst3.vibe").getFullPathName().toStdString();
        call (d, "project.save", {{"path", path}});
        call (d, "project.new");
        call (d, "project.open", {{"path", path}});
        pumpMessageLoop();
        CHECK (f.project().at ("tracks") == before.at ("tracks"));
    }
}

TEST_CASE ("T-040 AC1 device.addEffect inserts an effect at the index, before the track's fader",
           "[commands][devices][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;

    SECTION ("audio track: default appends, index 0 inserts first")
    {
        const auto first = f.addEffect (f.audio, f.testGain);
        CHECK (first.at ("index") == 0);
        const auto device = first.at ("device");
        CHECK (device.at ("kind") == "vst3");
        CHECK (device.at ("pluginId") == f.testGain);
        CHECK (device.at ("name") == "VibeTestGain");
        CHECK (device.at ("bypassed") == false);
        CHECK (f.devices (f.audio) == json::array ({device}));

        const auto second = f.addEffect (f.audio, f.testGain);
        CHECK (second.at ("index") == 1);
        const auto third = f.addEffect (f.audio, f.testGain, 0);
        CHECK (third.at ("index") == 0);
        const auto fourth = f.addEffect (f.audio, f.testGain, 2);
        CHECK (fourth.at ("index") == 2);
        CHECK (f.devices (f.audio) ==
               json::array ({third.at ("device"), device, fourth.at ("device"), second.at ("device")}));
        f.checkFaderLast (f.audio);
        CHECK (f.devices (f.midi) == json::array());
    }

    SECTION ("MIDI track: effects go after the instrument")
    {
        const auto instrument = f.addInstrument (f.midi, "synth");
        const auto effect = f.addEffect (f.midi, f.testGain);
        CHECK (effect.at ("index") == 1);
        const auto front = f.addEffect (f.midi, f.testGain, 1);
        CHECK (f.devices (f.midi) == json::array ({instrument, front.at ("device"), effect.at ("device")}));
        f.checkFaderLast (f.midi);

        // In front of the instrument, or past the end, is refused.
        CHECK (errorPath (callExpectingError (d, "device.addEffect",
                                              {{"trackId", f.midi}, {"pluginId", f.testGain}, {"index", 0}},
                                              ErrorCode::invalidParams)) == "params.index");
        CHECK (errorPath (callExpectingError (d, "device.addEffect",
                                              {{"trackId", f.midi}, {"pluginId", f.testGain}, {"index", 4}},
                                              ErrorCode::invalidParams)) == "params.index");
        CHECK (f.devices (f.midi).size() == 3);
    }

    SECTION ("a MIDI track without instrument takes effects at index 0")
    {
        CHECK (f.addEffect (f.midi, f.testGain).at ("index") == 0);
    }

    SECTION ("a track without fader (older project) still gets the effect")
    {
        auto* track = vibe::model::findTrack (f.edit(), f.audio);
        REQUIRE (track != nullptr);
        auto* fader = track->pluginList.findFirstPluginOfType<vibe::audio::TrackFaderPlugin>();
        REQUIRE (fader != nullptr);
        track->state.removeChild (fader->state, nullptr); // outside the undo history, like a pre-T-047 project
        pumpMessageLoop();
        const auto device = f.addEffect (f.audio, f.testGain).at ("device");
        CHECK (f.devices (f.audio) == json::array ({device}));
        // The fader added later by the mixer goes last.
        call (d, "mixer.setVolume", {{"trackId", f.audio}, {"volumeDb", -3}});
        f.checkFaderLast (f.audio);
    }

    callExpectingError (d, "device.addEffect", {{"trackId", "nope"}, {"pluginId", f.testGain}},
                        ErrorCode::trackNotFound);
}

TEST_CASE ("T-040 AC1 device.remove removes the device from project.get", "[commands][devices][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto instrument = f.addInstrument (f.midi, f.testSynth);
    const auto a = f.addEffect (f.midi, f.testGain).at ("device");
    const auto b = f.addEffect (f.midi, f.testGain).at ("device");

    CHECK (call (d, "device.remove", {{"deviceId", a.at ("id")}}) ==
           json ({{"removedDeviceId", a.at ("id")}, {"trackId", f.midi}}));
    pumpMessageLoop();
    CHECK (f.devices (f.midi) == json::array ({instrument, b}));

    call (d, "device.remove", {{"deviceId", instrument.at ("id")}});
    pumpMessageLoop();
    CHECK (f.devices (f.midi) == json::array ({b}));
    f.checkFaderLast (f.midi);

    auto missing = callExpectingError (d, "device.remove", {{"deviceId", a.at ("id")}}, ErrorCode::deviceNotFound);
    CHECK (missing.error().data.at ("deviceId") == a.at ("id"));
    CHECK (missing.toJson().at ("error").at ("code") == "device_not_found");
    callExpectingError (d, "device.remove", {{"deviceId", ""}}, ErrorCode::deviceNotFound);

    // The track's fader is not a device: its id is not accepted.
    auto* track = vibe::model::findTrack (f.edit(), f.midi);
    REQUIRE (track != nullptr);
    const auto faderId = track->pluginList[track->pluginList.size() - 1]->itemID.toString().toStdString();
    callExpectingError (d, "device.remove", {{"deviceId", faderId}}, ErrorCode::deviceNotFound);
    CHECK (f.devices (f.midi) == json::array ({b}));
}

TEST_CASE ("T-040 AC1 device.move reorders the chain in project.get", "[commands][devices][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;

    SECTION ("effects on an audio track")
    {
        const auto a = f.addEffect (f.audio, f.testGain).at ("device").at ("id").get<std::string>();
        const auto b = f.addEffect (f.audio, f.testGain).at ("device").at ("id").get<std::string>();
        const auto c = f.addEffect (f.audio, f.testGain).at ("device").at ("id").get<std::string>();

        auto moved = call (d, "device.move", {{"deviceId", a}, {"index", 2}});
        CHECK (moved.at ("index") == 2);
        CHECK (moved.at ("device").at ("id") == a);
        pumpMessageLoop();
        CHECK (f.deviceIds (f.audio) == std::vector<std::string>{b, c, a});

        call (d, "device.move", {{"deviceId", a}, {"index", 0}});
        pumpMessageLoop();
        CHECK (f.deviceIds (f.audio) == std::vector<std::string>{a, b, c});

        call (d, "device.move", {{"deviceId", c}, {"index", 1}});
        pumpMessageLoop();
        CHECK (f.deviceIds (f.audio) == std::vector<std::string>{a, c, b});
        f.checkFaderLast (f.audio);

        CHECK (errorPath (callExpectingError (d, "device.move", {{"deviceId", a}, {"index", 3}},
                                              ErrorCode::invalidParams)) == "params.index");
        callExpectingError (d, "device.move", {{"deviceId", "nope"}, {"index", 0}}, ErrorCode::deviceNotFound);
    }

    SECTION ("the instrument stays first")
    {
        const auto instrument = f.addInstrument (f.midi, "synth").at ("id").get<std::string>();
        const auto a = f.addEffect (f.midi, f.testGain).at ("device").at ("id").get<std::string>();
        const auto b = f.addEffect (f.midi, f.testGain).at ("device").at ("id").get<std::string>();

        call (d, "device.move", {{"deviceId", b}, {"index", 1}});
        pumpMessageLoop();
        CHECK (f.deviceIds (f.midi) == std::vector<std::string>{instrument, b, a});

        CHECK (errorPath (callExpectingError (d, "device.move", {{"deviceId", a}, {"index", 0}},
                                              ErrorCode::invalidParams)) == "params.index");
        CHECK (errorPath (callExpectingError (d, "device.move", {{"deviceId", instrument}, {"index", 1}},
                                              ErrorCode::invalidParams)) == "params.index");
        CHECK (f.deviceIds (f.midi) == std::vector<std::string>{instrument, b, a});
    }

    SECTION ("moving to the current index changes nothing and adds no undo step")
    {
        const auto a = f.addEffect (f.audio, f.testGain).at ("device").at ("id").get<std::string>();
        f.addEffect (f.audio, f.testGain);
        const auto before = f.project();
        CHECK (call (d, "device.move", {{"deviceId", a}, {"index", 0}}).at ("index") == 0);
        pumpMessageLoop();
        CHECK (f.project() == before);
        CHECK (call (d, "edit.getHistory").at ("undoDescription") == "device.addEffect");
    }
}

TEST_CASE ("T-040 AC1 device.setBypass changes the device's bypassed flag in project.get", "[commands][devices][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto instrument = f.addInstrument (f.midi, "synth");
    const auto effect = f.addEffect (f.midi, f.testGain).at ("device");

    auto result = call (d, "device.setBypass", {{"deviceId", effect.at ("id")}, {"bypassed", true}});
    pumpMessageLoop();
    auto bypassed = effect;
    bypassed["bypassed"] = true;
    CHECK (result.at ("device") == bypassed);
    CHECK (f.devices (f.midi) == json::array ({instrument, bypassed}));

    // Setting the current state changes nothing and adds no undo step.
    CHECK (call (d, "device.setBypass", {{"deviceId", effect.at ("id")}, {"bypassed", true}}).at ("device") ==
           bypassed);
    CHECK (call (d, "edit.getHistory").at ("undoDescription") == "device.setBypass");
    call (d, "edit.undo");
    pumpMessageLoop();
    CHECK (f.devices (f.midi) == json::array ({instrument, effect}));
    call (d, "edit.redo");
    pumpMessageLoop();

    // The built-in instrument can be bypassed too.
    result = call (d, "device.setBypass", {{"deviceId", instrument.at ("id")}, {"bypassed", true}});
    CHECK (result.at ("device").at ("bypassed") == true);
    result = call (d, "device.setBypass", {{"deviceId", effect.at ("id")}, {"bypassed", false}});
    pumpMessageLoop();
    CHECK (result.at ("device") == effect);
    CHECK (f.devices (f.midi).at (0).at ("bypassed") == true);
    CHECK (f.devices (f.midi).at (1).at ("bypassed") == false);

    callExpectingError (d, "device.setBypass", {{"deviceId", "nope"}, {"bypassed", true}}, ErrorCode::deviceNotFound);
}

TEST_CASE ("T-040 AC2 each device command is one undo step", "[commands][devices][vst3][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;

    // Runs a command, then checks undo restores the state before and redo the state after it.
    const auto checkUndoable = [&] (const std::string& method, const json& params)
    {
        const auto before = f.project();
        call (d, method, params);
        pumpMessageLoop();
        const auto after = f.project();
        CHECK (after != before);
        undo (d, method);
        CHECK (f.project() == before);
        redo (d);
        CHECK (f.project() == after);
    };

    checkUndoable ("device.addInstrument", {{"trackId", f.midi}, {"pluginId", f.testSynth}});
    checkUndoable ("device.addInstrument", {{"trackId", f.midi}, {"pluginId", "synth"}}); // replaces
    checkUndoable ("device.addEffect", {{"trackId", f.midi}, {"pluginId", f.testGain}});
    checkUndoable ("device.addEffect", {{"trackId", f.audio}, {"pluginId", f.testGain}});
    checkUndoable ("device.addEffect", {{"trackId", f.midi}, {"pluginId", f.testGain}, {"index", 1}});

    const auto ids = f.deviceIds (f.midi);
    REQUIRE (ids.size() == 3);
    checkUndoable ("device.move", {{"deviceId", ids[2]}, {"index", 1}});
    checkUndoable ("device.setBypass", {{"deviceId", ids[1]}, {"bypassed", true}});
    checkUndoable ("device.setBypass", {{"deviceId", ids[0]}, {"bypassed", true}});
    checkUndoable ("device.remove", {{"deviceId", ids[1]}});
    checkUndoable ("device.remove", {{"deviceId", ids[0]}});

    // Undo everything back to the empty chains, then redo it all.
    const auto end = f.project();
    for (int i = 0; i < 10; ++i)
        call (d, "edit.undo");
    pumpMessageLoop();
    CHECK (f.devices (f.midi) == json::array());
    CHECK (f.devices (f.audio) == json::array());
    for (int i = 0; i < 10; ++i)
        call (d, "edit.redo");
    pumpMessageLoop();
    CHECK (f.project() == end);
    f.checkFaderLast (f.midi);
    f.checkFaderLast (f.audio);
}

TEST_CASE ("T-040 AC3 VibeTestSynth + VibeTestGain renders a golden; with the gain bypassed the synth golden",
           "[golden][devices][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;
    f.addInstrument (f.midi, f.testSynth);
    addC4Clip (f);

    // VibeTestSynth alone: C4 (261.63 Hz) sine at amplitude 0.5 (gain 0.5 x velocity 127/127), through track and
    // master at 0 dB (re-recorded in T-049; before, Tracktion's default -3 dB master made it 0.354).
    const auto synthOnly = renderMaster (f, f.testEngine.tempDir().file ("synth-stereo.wav"));
    const auto noteEnd = static_cast<int> (0.5 * renderRate);
    const auto synthPeak = peakOf (synthOnly, 0, noteEnd);
    CHECK (std::abs (synthPeak - 0.5f) < 0.001f);
    CHECK (juce::exactlyEqual (
        peakOf (synthOnly, noteEnd + static_cast<int> (0.02 * renderRate), synthOnly.getNumSamples()), 0.0f));
    checkGolden (monoGoldenCandidate (synthOnly, f.testEngine.tempDir().file ("synth-mono.wav")),
                 "vst3-testsynth-c4-1beat-mono-16bit.wav");

    // + VibeTestGain at -6 dB.
    const auto gain = f.addEffect (f.midi, f.testGain).at ("device").at ("id").get<std::string>();
    setTestGainMinus6Db (f, gain);
    const auto withGain = renderMaster (f, f.testEngine.tempDir().file ("gain-stereo.wav"));
    const auto expectedGain = juce::Decibels::decibelsToGain (-6.0f);
    CHECK (std::abs (peakOf (withGain, 0, noteEnd) - synthPeak * expectedGain) < 0.001f);
    checkGolden (monoGoldenCandidate (withGain, f.testEngine.tempDir().file ("gain-mono.wav")),
                 "vst3-testsynth-testgain-minus6db-c4-1beat-mono-16bit.wav");

    // Gain bypassed: the synth golden again.
    call (d, "device.setBypass", {{"deviceId", gain}, {"bypassed", true}});
    pumpMessageLoop();
    const auto bypassed = renderMaster (f, f.testEngine.tempDir().file ("bypassed-stereo.wav"));
    checkGolden (monoGoldenCandidate (bypassed, f.testEngine.tempDir().file ("bypassed-mono.wav")),
                 "vst3-testsynth-c4-1beat-mono-16bit.wav");

    // And back on: the gain golden.
    call (d, "device.setBypass", {{"deviceId", gain}, {"bypassed", false}});
    pumpMessageLoop();
    const auto again = renderMaster (f, f.testEngine.tempDir().file ("again-stereo.wav"));
    checkGolden (monoGoldenCandidate (again, f.testEngine.tempDir().file ("again-mono.wav")),
                 "vst3-testsynth-testgain-minus6db-c4-1beat-mono-16bit.wav");
}

TEST_CASE ("T-040 AC4 an effect id as instrument, or an unknown id, returns invalid_params",
           "[commands][devices][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;
    f.addInstrument (f.midi, "synth");
    const auto before = f.project();

    SECTION ("device.addInstrument with an effect id")
    {
        auto r = callExpectingError (d, "device.addInstrument", {{"trackId", f.midi}, {"pluginId", f.testGain}},
                                     ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.pluginId");
        CHECK (r.error().message.find ("device.addEffect") != std::string::npos);
    }

    SECTION ("device.addInstrument with an unknown id")
    {
        for (const auto* id : {"theremin", "vst3:00000000", "", "Synth"})
        {
            auto r = callExpectingError (d, "device.addInstrument", {{"trackId", f.midi}, {"pluginId", id}},
                                         ErrorCode::invalidParams);
            CHECK (errorPath (r) == "params.pluginId");
            CHECK (r.error().message.find ("\"synth\"") != std::string::npos); // lists what is available
            CHECK (r.error().message.find (f.testSynth) != std::string::npos);
        }
    }

    SECTION ("device.addEffect with an instrument id")
    {
        for (const auto& id : {std::string ("synth"), f.testSynth})
        {
            auto r = callExpectingError (d, "device.addEffect", {{"trackId", f.midi}, {"pluginId", id}},
                                         ErrorCode::invalidParams);
            CHECK (errorPath (r) == "params.pluginId");
            CHECK (r.error().message.find ("device.addInstrument") != std::string::npos);
        }
    }

    SECTION ("device.addEffect with an unknown id")
    {
        for (const auto* id : {"no-such-effect", "vst3:00000000", ""})
        {
            auto r = callExpectingError (d, "device.addEffect", {{"trackId", f.audio}, {"pluginId", id}},
                                         ErrorCode::invalidParams);
            CHECK (errorPath (r) == "params.pluginId");
            CHECK (r.error().message.find (f.testGain) != std::string::npos);
        }
    }

    SECTION ("kind that does not match the plugin")
    {
        auto r = callExpectingError (d, "device.addInstrument",
                                     {{"trackId", f.midi}, {"kind", "builtin"}, {"pluginId", f.testSynth}},
                                     ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.kind");
        r = callExpectingError (d, "device.addInstrument", {{"trackId", f.midi}, {"kind", "vst3"}},
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.kind");
    }

    CHECK (f.project() == before);
    CHECK (call (d, "edit.getHistory").at ("undoDescription") == "device.addInstrument");
}

namespace
{
/** Plays for about `seconds` on the real-time null device and stops; the VST3 plugins are prepared for playback
    (Tracktion's ExternalPlugin::initialise() then rewrites the plugin descriptions, see saveAndCheck). */
void playBriefly (Fixture& f, double seconds = 0.5)
{
    REQUIRE (call (f.dispatcher, "transport.play").at ("playing") == true);
    pumpMessageLoop (static_cast<int> (seconds * 1000.0));
    CHECK (call (f.dispatcher, "transport.get").at ("playing") == true);
    call (f.dispatcher, "transport.stop");
    pumpMessageLoop();
}

void renderSong (Fixture& f, const juce::File& file)
{
    call (f.dispatcher, "project.render", {{"path", file.getFullPathName().toStdString()}});
    pumpMessageLoop();
}

/** project.save succeeds, leaves the undo history as it was (no new step, redo still possible) and the project
    clean; the saved project opens with the same tracks and devices. */
void saveAndCheck (Fixture& f, const std::string& path)
{
    auto& d = f.dispatcher;
    const auto historyBefore = call (d, "edit.getHistory");
    const auto tracksBefore = f.project().at ("tracks");

    call (d, "project.save", {{"path", path}});
    pumpMessageLoop();

    CHECK (call (d, "edit.getHistory") == historyBefore);
    const auto after = f.project();
    CHECK (after.at ("dirty") == false);
    CHECK (after.at ("tracks") == tracksBefore);
    CHECK (f.dispatcher.context().project()->undoManager().getNumActionsInCurrentTransaction() == 0);
}

void openAndCheck (Fixture& f, const std::string& path, const json& expectedTracks)
{
    call (f.dispatcher, "project.open", {{"path", path}});
    pumpMessageLoop (200);
    const auto opened = f.project();
    CHECK (opened.at ("dirty") == false);
    CHECK (opened.at ("tracks") == expectedTracks);
}

/** MIDI track with VibeTestSynth + VibeTestGain (bypassed), a 1-beat C4 clip, and an audio track with
    VibeTestGain. */
void addVst3Chain (Fixture& f)
{
    f.addInstrument (f.midi, f.testSynth);
    const auto gain = f.addEffect (f.midi, f.testGain).at ("device");
    call (f.dispatcher, "device.setBypass", {{"deviceId", gain.at ("id")}, {"bypassed", true}});
    f.addEffect (f.audio, f.testGain);
    addC4Clip (f);
}
} // namespace

TEST_CASE ("T-040 review: project.save works after playback, render and open with VST3 devices (dirty stays right)",
           "[commands][devices][vst3][project]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    auto& d = f.dispatcher;
    pumpMessageLoop (200); // let Tracktion finish its asynchronous device set-up before playing
    addVst3Chain (f);

    vibe::test::TempDir dir;
    const auto path = dir.file ("song.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", path}});
    pumpMessageLoop();
    const auto tracks = f.project().at ("tracks");

    SECTION ("render, then save")
    {
        renderSong (f, dir.file ("mix.wav"));
        saveAndCheck (f, path);
        renderSong (f, dir.file ("mix2.wav"));
        saveAndCheck (f, path);
        openAndCheck (f, path, tracks);
        saveAndCheck (f, path);
    }

    SECTION ("play, then save")
    {
        playBriefly (f);
        saveAndCheck (f, path);
        playBriefly (f);
        saveAndCheck (f, path);
        openAndCheck (f, path, tracks);
        saveAndCheck (f, path);
    }

    SECTION ("open, then save")
    {
        openAndCheck (f, path, tracks);
        saveAndCheck (f, path);
        openAndCheck (f, path, tracks);
        saveAndCheck (f, path);
    }

    SECTION ("open, play, then save")
    {
        openAndCheck (f, path, tracks);
        playBriefly (f);
        saveAndCheck (f, path);
        renderSong (f, dir.file ("mix.wav"));
        saveAndCheck (f, path);
        openAndCheck (f, path, tracks);
        playBriefly (f);
        saveAndCheck (f, path);
    }

    SECTION ("plugin state changed outside commands is saved, without an undo step")
    {
        const auto gain = f.devices (f.audio).at (0).at ("id").get<std::string>();
        setTestGainMinus6Db (f, gain);
        playBriefly (f);
        saveAndCheck (f, path);
        openAndCheck (f, path, tracks);

        const auto location = vibe::model::findDevice (f.edit(), gain);
        REQUIRE (location.has_value());
        bool found = false;
        for (auto* parameter : location->plugin->getAutomatableParameters())
        {
            if (parameter->getParameterName() == "Gain")
            {
                found = true;
                CHECK (std::abs (parameter->getCurrentValue() - 0.75f) < 0.001f);
            }
        }
        CHECK (found);
    }

    SECTION ("a change after playback makes the project dirty; saving makes it clean; undo/redo survive the save")
    {
        playBriefly (f);
        const auto device = f.devices (f.audio).at (0).at ("id");
        call (d, "device.setBypass", {{"deviceId", device}, {"bypassed", true}});
        pumpMessageLoop();
        CHECK (f.project().at ("dirty") == true);
        saveAndCheck (f, path);

        // Undo past the save point, save there, redo: the redo step survives the save.
        undo (d, "device.setBypass");
        CHECK (f.project().at ("dirty") == true);
        playBriefly (f);
        saveAndCheck (f, path);
        CHECK (call (d, "edit.getHistory").at ("canRedo") == true);
        redo (d);
        CHECK (f.project().at ("dirty") == true);
        CHECK (f.devices (f.audio).at (0).at ("bypassed") == true);
        saveAndCheck (f, path);
        openAndCheck (f, path, f.project().at ("tracks"));
    }
}

TEST_CASE ("T-040 review: device.remove keeps the plugin's current state for undo", "[commands][devices][vst3][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto gain = f.addEffect (f.audio, f.testGain).at ("device").at ("id").get<std::string>();
    setTestGainMinus6Db (f, gain);

    // The plugin's state now (gain -6 dB) differs from its state when it was inserted (0 dB).
    auto location = vibe::model::findDevice (f.edit(), gain);
    REQUIRE (location.has_value());
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (location->plugin);
    REQUIRE (external != nullptr);
    REQUIRE (external->getAudioPluginInstance() != nullptr);
    juce::MemoryBlock chunk;
    external->getAudioPluginInstance()->getStateInformation (chunk);
    const auto currentState = chunk.toBase64Encoding();
    REQUIRE (external->state.getProperty (tracktion::IDs::state).toString() != currentState);

    call (d, "device.remove", {{"deviceId", gain}});
    pumpMessageLoop();
    undo (d, "device.remove");

    location = vibe::model::findDevice (f.edit(), gain);
    REQUIRE (location.has_value());
    CHECK (location->plugin->state.getProperty (tracktion::IDs::state).toString() == currentState);
}
