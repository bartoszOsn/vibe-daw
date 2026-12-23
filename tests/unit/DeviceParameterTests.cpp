// T-041: device parameters (device.listParameters, device.getParameter, device.setParameter) with the built-in
// synth and the test VST3 plugins.
// AC1: setting VibeTestGain's gain (`gainDb`) to -6 dB lowers the rendered peak by 6.0 +/- 0.1 dB.
// AC2: listParameters for the built-in synth and for VibeTestSynth returns >= 1 parameter with name, value and
//      display text.
// AC3: setParameter is undoable; an out-of-range value returns invalid_params.
// Also: set parameters survive save -> open (stable ids), play -> save keeps working, consecutive changes of one
// parameter coalesce only within one command call (edit.batch), and track.delete / device.remove keep the
// current plugin state for undo (ADR-063).

#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/BuiltinSynth.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>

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

std::string catalogueId (CommandDispatcher& dispatcher, const std::string& name)
{
    const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
    for (const auto& plugin : plugins)
        if (plugin.at ("name") == name)
            return plugin.at ("id").get<std::string>();
    FAIL ("plugin " << name << " is not in plugins.list");
    return {};
}

/** Project with a MIDI track "Keys" (empty chain); the test VST3 plugins scanned into the catalogue. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string midi;
    std::string testSynth;
    std::string testGain;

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
        midi = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Keys"}})
                   .at ("track")
                   .at ("id")
                   .get<std::string>();
        pumpMessageLoop();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    std::string addInstrument (const std::string& pluginId)
    {
        auto id = call (dispatcher, "device.addInstrument", {{"trackId", midi}, {"pluginId", pluginId}})
                      .at ("device")
                      .at ("id")
                      .get<std::string>();
        pumpMessageLoop();
        return id;
    }

    std::string addEffect (const std::string& pluginId)
    {
        auto id = call (dispatcher, "device.addEffect", {{"trackId", midi}, {"pluginId", pluginId}})
                      .at ("device")
                      .at ("id")
                      .get<std::string>();
        pumpMessageLoop();
        return id;
    }

    json parameters (const std::string& deviceId)
    {
        const auto result = call (dispatcher, "device.listParameters", {{"deviceId", deviceId}});
        CHECK (result.at ("deviceId") == deviceId);
        return result.at ("parameters");
    }

    /** The parameter called `name` (device.listParameters). */
    json parameterNamed (const std::string& deviceId, const std::string& name)
    {
        const auto all = parameters (deviceId);
        for (const auto& parameter : all)
            if (parameter.at ("name") == name)
                return parameter;
        FAIL ("device " << deviceId << " has no parameter " << name);
        return {};
    }

    json get (const std::string& deviceId, const std::string& parameterId)
    {
        return call (dispatcher, "device.getParameter", {{"deviceId", deviceId}, {"parameterId", parameterId}})
            .at ("parameter");
    }

    json set (const std::string& deviceId, const std::string& parameterId, const std::string& field, double value)
    {
        auto result = call (dispatcher, "device.setParameter",
                            {{"deviceId", deviceId}, {"parameterId", parameterId}, {field, value}})
                          .at ("parameter");
        pumpMessageLoop();
        return result;
    }

    std::string gainParameterId (const std::string& gainDevice)
    {
        return parameterNamed (gainDevice, "Gain").at ("id").get<std::string>();
    }
};

void undo (CommandDispatcher& d, const std::string& description)
{
    CHECK (call (d, "edit.undo") == json ({{"applied", true}, {"description", description}}));
    pumpMessageLoop();
}

void redo (CommandDispatcher& d)
{
    CHECK (call (d, "edit.redo").at ("applied") == true);
    pumpMessageLoop();
}

/** A 1-beat clip on the MIDI track with C4, velocity 127. */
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

/** Peak of the master render of the first 0.5 s (the note), both channels. */
float renderedPeak (Fixture& f, const juce::String& name)
{
    vibe::RenderOptions options;
    options.sampleRate = 48000.0;
    options.blockSize = 512;
    options.bitDepth = 32;
    const auto file = f.testEngine.tempDir().file (name);
    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (0.5));
    const auto render = vibe::renderToWav (f.edit(), range, file, options);
    INFO (render.error);
    REQUIRE (render.ok);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                     static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    float peak = 0.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        peak = std::max (peak, buffer.getMagnitude (ch, 0, buffer.getNumSamples()));
    return peak;
}

double dbChange (float before, float after)
{
    return 20.0 * std::log10 (static_cast<double> (after) / static_cast<double> (before));
}

void checkHasNameValueText (const json& parameter)
{
    INFO (parameter.dump());
    CHECK_FALSE (parameter.at ("id").get<std::string>().empty());
    CHECK_FALSE (parameter.at ("name").get<std::string>().empty());
    CHECK_FALSE (parameter.at ("text").get<std::string>().empty());
    const auto value = parameter.at ("normalized").get<double>();
    CHECK (value >= 0.0);
    CHECK (value <= 1.0);
}
} // namespace

TEST_CASE ("T-041 AC1 setting VibeTestGain gainDb to -6 lowers the rendered peak by 6.0 +/- 0.1 dB",
           "[commands][devices][parameters][vst3]")
{
    Fixture f;
    f.addInstrument (f.testSynth);
    const auto gain = f.addEffect (f.testGain);
    addC4Clip (f);

    const auto parameter = f.parameterNamed (gain, "Gain");
    CHECK (parameter.at ("unit") == "dB");
    CHECK (parameter.at ("minValue") == -60.0);
    CHECK (parameter.at ("maxValue") == 12.0);
    CHECK (parameter.at ("value") == 0.0);
    const auto id = parameter.at ("id").get<std::string>();

    const auto before = renderedPeak (f, "before.wav");
    REQUIRE (before > 0.1f);

    const auto changed = f.set (gain, id, "value", -6.0);
    CHECK (changed.at ("id") == id);
    CHECK (std::abs (changed.at ("value").get<double>() + 6.0) < 1e-6);
    CHECK (std::abs (changed.at ("normalized").get<double>() - 0.75) < 1e-6); // -60..+12 dB, linear
    CHECK (changed.at ("text") == "-6.0 dB");
    CHECK (f.get (gain, id) == changed);

    const auto after = renderedPeak (f, "after.wav");
    const auto change = dbChange (before, after);
    INFO ("peak change " << change << " dB");
    CHECK (std::abs (change + 6.0) <= 0.1);

    SECTION ("the same with a normalized value")
    {
        f.set (gain, id, "normalized", 1.0); // +12 dB
        f.set (gain, id, "normalized", 0.75);
        CHECK (std::abs (dbChange (before, renderedPeak (f, "normalized.wav")) + 6.0) <= 0.1);
    }
}

TEST_CASE ("T-048 device.listParameters / setParameter work on an effect of a return track",
           "[commands][devices][parameters][vst3][sends]")
{
    Fixture f;
    auto& d = f.dispatcher;
    f.addInstrument (f.testSynth);
    addC4Clip (f);
    const auto returnId =
        call (d, "track.create", {{"kind", "return"}, {"name", "Return"}}).at ("track").at ("id").get<std::string>();
    pumpMessageLoop();
    const auto gain = call (d, "device.addEffect", {{"trackId", returnId}, {"pluginId", f.testGain}})
                          .at ("device")
                          .at ("id")
                          .get<std::string>();
    pumpMessageLoop();
    // Only the return reaches the master: the MIDI track's fader is down, its pre-fader send feeds the return.
    call (d, "mixer.setVolume", {{"trackId", f.midi}, {"volumeDb", -100}});
    call (d, "send.add", {{"trackId", f.midi}, {"returnTrackId", returnId}, {"levelDb", 0}, {"preFader", true}});
    pumpMessageLoop();

    const auto parameter = f.parameterNamed (gain, "Gain");
    CHECK (parameter.at ("value") == 0.0);
    const auto id = parameter.at ("id").get<std::string>();

    const auto before = renderedPeak (f, "return-before.wav");
    REQUIRE (before > 0.1f);

    const auto changed = f.set (gain, id, "value", -6.0);
    CHECK (std::abs (changed.at ("value").get<double>() + 6.0) < 1e-6);
    CHECK (f.get (gain, id) == changed);
    const auto change = dbChange (before, renderedPeak (f, "return-after.wav"));
    INFO ("peak change " << change << " dB");
    CHECK (std::abs (change + 6.0) <= 0.1);

    undo (d, "device.setParameter");
    CHECK (f.get (gain, id).at ("value") == 0.0);
}

TEST_CASE ("T-041 AC1 setting the built-in synth's level to -6 lowers the rendered peak by 6.0 +/- 0.1 dB",
           "[commands][devices][parameters]")
{
    Fixture f;
    const auto synth = f.addInstrument ("synth");
    addC4Clip (f);
    const auto before = renderedPeak (f, "synth-before.wav");
    REQUIRE (before > 0.1f);
    const auto level = f.set (synth, "level", "value", -6.0);
    CHECK (level.at ("text") == "-6.0 dB");
    CHECK (std::abs (dbChange (before, renderedPeak (f, "synth-after.wav")) + 6.0) <= 0.1);
}

TEST_CASE ("T-041 AC2 listParameters for the built-in synth and VibeTestSynth returns parameters with name, value "
           "and display text",
           "[commands][devices][parameters][vst3]")
{
    Fixture f;
    auto& d = f.dispatcher;

    SECTION ("built-in synth")
    {
        const auto synth = f.addInstrument ("synth");
        const auto parameters = f.parameters (synth);
        REQUIRE (parameters.size() >= 1);
        for (const auto& parameter : parameters)
            checkHasNameValueText (parameter);

        const auto level = f.get (synth, "level");
        CHECK (level == parameters.at (0));
        CHECK (level.at ("name") == "Level");
        CHECK (level.at ("text") == "0.0 dB");
        CHECK (level.at ("unit") == "dB");
        CHECK (level.at ("value") == 0.0);
        CHECK (level.at ("minValue") == -60.0);
        CHECK (level.at ("maxValue") == 6.0);
        CHECK (std::abs (level.at ("defaultNormalized").get<double>() - 60.0 / 66.0) < 1e-6);
    }

    SECTION ("VibeTestSynth")
    {
        const auto synth = f.addInstrument (f.testSynth);
        const auto parameters = f.parameters (synth);
        REQUIRE (parameters.size() >= 1);
        for (const auto& parameter : parameters)
            checkHasNameValueText (parameter);
        for (const auto& parameter : parameters)
        {
            CHECK (parameter.at ("name") != "Bypass"); // device.setBypass bypasses devices
            // Tracktion's host-side dry/wet parameters of every hosted plugin are not the plugin's own.
            CHECK (parameter.at ("name") != "Dry Level");
            CHECK (parameter.at ("name") != "Wet Level");
        }
        // ... although Tracktion has them on the plugin (so the checks above discriminate).
        const auto location = vibe::model::findDevice (f.edit(), synth);
        REQUIRE (location.has_value());
        juce::StringArray tracktionNames;
        for (auto* parameter : location->plugin->getAutomatableParameters())
            tracktionNames.add (parameter->getParameterName());
        CHECK (tracktionNames.contains ("Dry Level"));
        CHECK (tracktionNames.contains ("Wet Level"));
        const auto gain = f.parameterNamed (synth, "Gain");
        CHECK (std::abs (gain.at ("normalized").get<double>() - 0.5) < 1e-6); // program "Default"
        CHECK (f.get (synth, gain.at ("id").get<std::string>()) == gain);
    }

    SECTION ("unknown device or parameter")
    {
        const auto synth = f.addInstrument ("synth");
        callExpectingError (d, "device.listParameters", {{"deviceId", "nope"}}, ErrorCode::deviceNotFound);
        callExpectingError (d, "device.getParameter", {{"deviceId", "nope"}, {"parameterId", "level"}},
                            ErrorCode::deviceNotFound);
        const auto r = callExpectingError (d, "device.getParameter", {{"deviceId", synth}, {"parameterId", "cutoff"}},
                                           ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.parameterId");
        CHECK (r.error().message.find ("\"level\"") != std::string::npos); // lists what exists
    }
}

TEST_CASE ("T-041 AC3 setParameter is undoable; an out-of-range value returns invalid_params",
           "[commands][devices][parameters][vst3][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto synth = f.addInstrument ("synth");
    const auto gain = f.addEffect (f.testGain);
    const auto gainId = f.gainParameterId (gain);

    SECTION ("built-in parameter: undo and redo")
    {
        f.set (synth, "level", "value", -12.0);
        CHECK (f.get (synth, "level").at ("value") == -12.0);
        undo (d, "device.setParameter");
        CHECK (f.get (synth, "level").at ("value") == 0.0);
        redo (d);
        CHECK (f.get (synth, "level").at ("value") == -12.0);
    }

    SECTION ("VST3 parameter: undo and redo")
    {
        f.set (gain, gainId, "value", -6.0);
        undo (d, "device.setParameter");
        CHECK (f.get (gain, gainId).at ("value") == 0.0);
        redo (d);
        CHECK (f.get (gain, gainId).at ("value") == -6.0);
    }

    SECTION ("each call is its own undo step; changes inside one edit.batch coalesce")
    {
        f.set (gain, gainId, "value", -6.0);
        f.set (gain, gainId, "value", -12.0);
        undo (d, "device.setParameter");
        CHECK (f.get (gain, gainId).at ("value") == -6.0);
        undo (d, "device.setParameter");
        CHECK (f.get (gain, gainId).at ("value") == 0.0);

        call (d, "edit.batch",
              {{"commands",
                {{{"method", "device.setParameter"},
                  {"params", {{"deviceId", gain}, {"parameterId", gainId}, {"value", -3.0}}}},
                 {{"method", "device.setParameter"},
                  {"params", {{"deviceId", gain}, {"parameterId", gainId}, {"value", -9.0}}}},
                 {{"method", "device.setParameter"},
                  {"params", {{"deviceId", synth}, {"parameterId", "level"}, {"value", -1.0}}}},
                 {{"method", "device.setParameter"},
                  {"params", {{"deviceId", synth}, {"parameterId", "level"}, {"value", -2.0}}}}}}});
        pumpMessageLoop();
        CHECK (f.get (gain, gainId).at ("value") == -9.0);
        CHECK (f.get (synth, "level").at ("value") == -2.0);
        undo (d, "edit.batch");
        CHECK (f.get (gain, gainId).at ("value") == 0.0);
        CHECK (f.get (synth, "level").at ("value") == 0.0);
        CHECK (call (d, "edit.getHistory").at ("undoDescription") == "device.addEffect");
    }

    SECTION ("consecutive changes of one parameter in one transaction are one undo action")
    {
        auto& undoManager = d.context().project()->undoManager();
        const auto gainLocation = vibe::model::findDevice (f.edit(), gain);
        const auto synthLocation = vibe::model::findDevice (f.edit(), synth);
        REQUIRE (gainLocation.has_value());
        REQUIRE (synthLocation.has_value());

        undoManager.beginNewTransaction ("test");
        CHECK (vibe::model::setDeviceParameter (*gainLocation->plugin, gainId, 0.5f));
        CHECK (vibe::model::setDeviceParameter (*gainLocation->plugin, gainId, 0.25f));
        CHECK (vibe::model::setDeviceParameter (*gainLocation->plugin, gainId, 0.1f));
        CHECK (undoManager.getNumActionsInCurrentTransaction() == 1);
        CHECK (vibe::model::setDeviceParameter (*synthLocation->plugin, "level", 0.5f));
        CHECK (vibe::model::setDeviceParameter (*synthLocation->plugin, "level", 0.25f));
        CHECK (undoManager.getNumActionsInCurrentTransaction() == 2);
        CHECK_FALSE (vibe::model::setDeviceParameter (*synthLocation->plugin, "nope", 0.25f));

        // Undone together (checked through the model: the dispatcher expects no undo changes between commands).
        CHECK (undoManager.undo());
        CHECK (vibe::model::deviceParameter (*gainLocation->plugin, gainId)->value_ == 0.0);
        CHECK (vibe::model::deviceParameter (*synthLocation->plugin, "level")->value_ == 0.0);
    }

    SECTION ("setting the current value adds no undo step")
    {
        f.set (gain, gainId, "value", 0.0);
        f.set (synth, "level", "value", 0.0);
        CHECK (call (d, "edit.getHistory").at ("undoDescription") == "device.addEffect");
    }

    SECTION ("out-of-range and malformed values return invalid_params and change nothing")
    {
        const auto before = call (d, "project.get");
        const auto history = call (d, "edit.getHistory");
        const json cases[] = {
            {{"deviceId", gain}, {"parameterId", gainId}, {"value", 12.5}},
            {{"deviceId", gain}, {"parameterId", gainId}, {"value", -61}},
            {{"deviceId", gain}, {"parameterId", gainId}, {"normalized", 1.01}},
            {{"deviceId", gain}, {"parameterId", gainId}, {"normalized", -0.5}},
            {{"deviceId", synth}, {"parameterId", "level"}, {"value", 7}},
            {{"deviceId", synth}, {"parameterId", "level"}, {"value", -100}},
            {{"deviceId", synth}, {"parameterId", "level"}, {"normalized", 2}},
            {{"deviceId", synth}, {"parameterId", "level"}},
            {{"deviceId", synth}, {"parameterId", "level"}, {"value", 0}, {"normalized", 0.5}},
        };
        for (const auto& params : cases)
        {
            const auto r = callExpectingError (d, "device.setParameter", params, ErrorCode::invalidParams);
            const auto path = errorPath (r);
            CHECK ((path == "params.value" || path == "params.normalized"));
        }
        auto r =
            callExpectingError (d, "device.setParameter", {{"deviceId", synth}, {"parameterId", "nope"}, {"value", 0}},
                                ErrorCode::invalidParams);
        CHECK (errorPath (r) == "params.parameterId");
        callExpectingError (d, "device.setParameter", {{"deviceId", "nope"}, {"parameterId", "level"}, {"value", 0}},
                            ErrorCode::deviceNotFound);

        CHECK (call (d, "project.get") == before);
        CHECK (call (d, "edit.getHistory") == history);
        CHECK (f.get (gain, gainId).at ("value") == 0.0);
        CHECK (f.get (synth, "level").at ("value") == 0.0);
    }

    SECTION ("undo of a track deletion restores the plugins with the values set before (ADR-063)")
    {
        f.set (gain, gainId, "value", -6.0);
        f.set (synth, "level", "value", -12.0);

        // Tracktion's plugin cache may hand back the same live plugin on undo; what must be right is the tree,
        // from which the plugin is recreated once the cache has dropped it (and which a later undo step restores).
        const auto liveState = [&f, &gain]
        {
            const auto location = vibe::model::findDevice (f.edit(), gain);
            REQUIRE (location.has_value());
            auto* external = dynamic_cast<tracktion::ExternalPlugin*> (location->plugin);
            REQUIRE (external != nullptr);
            REQUIRE (external->getAudioPluginInstance() != nullptr);
            juce::MemoryBlock chunk;
            external->getAudioPluginInstance()->getStateInformation (chunk);
            return std::make_pair (chunk.toBase64Encoding(),
                                   external->state.getProperty (tracktion::IDs::state).toString());
        };
        const auto [currentChunk, treeChunk] = liveState();
        REQUIRE (currentChunk != treeChunk); // the tree still holds the state from insertion (0 dB)

        call (d, "track.delete", {{"trackId", f.midi}});
        pumpMessageLoop();
        undo (d, "track.delete");
        CHECK (liveState().second == currentChunk);
        CHECK (f.get (gain, gainId).at ("value") == -6.0);
        CHECK (f.get (synth, "level").at ("value") == -12.0);

        // Undoing the parameter changes works on the recreated plugins too.
        undo (d, "device.setParameter");
        CHECK (f.get (synth, "level").at ("value") == 0.0);
        undo (d, "device.setParameter");
        CHECK (f.get (gain, gainId).at ("value") == 0.0);
        redo (d);
        CHECK (f.get (gain, gainId).at ("value") == -6.0);
    }

    SECTION ("a group and its tracks: analysis plays the plugins as they are now, and undoing the deletion of the "
             "group restores them (T-123)")
    {
        const auto group = call (d, "track.group", {{"trackIds", {f.midi}}}).at ("group").at ("id");
        const auto groupGain = call (d, "device.addEffect", {{"trackId", group}, {"pluginId", f.testGain}})
                                   .at ("device")
                                   .at ("id")
                                   .get<std::string>();
        const auto clip = call (d, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 2}});
        call (d, "notes.add",
              {{"clipId", clip.at ("clip").at ("id")}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 2}}}}});
        const auto peak = [&]
        {
            return call (d, "analysis.analyze", {{"target", "tracks"}, {"trackIds", {group}}, {"start", 0}, {"end", 1}})
                .at ("levels")
                .at ("samplePeakDb")
                .get<double>();
        };
        const auto flat = peak();
        REQUIRE (flat > -60.0);
        f.set (gain, gainId, "value", -6.0);
        f.set (groupGain, gainId, "value", -12.0);
        CHECK (std::abs (peak() - (flat - 18.0)) < 0.1);

        call (d, "track.delete", {{"trackId", group}});
        pumpMessageLoop();
        undo (d, "track.delete");
        CHECK (f.get (gain, gainId).at ("value") == -6.0);
        CHECK (f.get (groupGain, gainId).at ("value") == -12.0);
        CHECK (std::abs (peak() - (flat - 18.0)) < 0.1);
    }

    SECTION ("undo of device.remove restores the plugin with the value set before")
    {
        f.set (gain, gainId, "value", -6.0);
        call (d, "device.remove", {{"deviceId", gain}});
        pumpMessageLoop();
        undo (d, "device.remove");
        CHECK (f.get (gain, gainId).at ("value") == -6.0);
        undo (d, "device.setParameter");
        CHECK (f.get (gain, gainId).at ("value") == 0.0);
        redo (d);
        CHECK (f.get (gain, gainId).at ("value") == -6.0);
    }
}

namespace
{
void playBriefly (Fixture& f, double seconds = 0.5)
{
    REQUIRE (call (f.dispatcher, "transport.play").at ("playing") == true);
    pumpMessageLoop (static_cast<int> (seconds * 1000.0));
    call (f.dispatcher, "transport.stop");
    pumpMessageLoop();
}

/** project.save leaves the undo history as it was and the project clean. */
void save (Fixture& f, const std::string& path)
{
    const auto history = call (f.dispatcher, "edit.getHistory");
    call (f.dispatcher, "project.save", {{"path", path}});
    pumpMessageLoop();
    CHECK (call (f.dispatcher, "edit.getHistory") == history);
    CHECK (call (f.dispatcher, "project.get").at ("dirty") == false);
}
} // namespace

TEST_CASE ("T-041 set parameters survive project.save and project.open with the same ids",
           "[commands][devices][parameters][vst3][project]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    pumpMessageLoop (200);
    auto& d = f.dispatcher;
    const auto synth = f.addInstrument ("synth");
    const auto gain = f.addEffect (f.testGain);
    const auto vstSynthTrack = call (d, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    const auto vstSynth = call (d, "device.addInstrument", {{"trackId", vstSynthTrack}, {"pluginId", f.testSynth}})
                              .at ("device")
                              .at ("id")
                              .get<std::string>();
    addC4Clip (f);
    pumpMessageLoop();
    const auto gainId = f.gainParameterId (gain);
    const auto vstSynthGainId = f.gainParameterId (vstSynth);

    vibe::test::TempDir dir;
    const auto path = dir.file ("song.vibe").getFullPathName().toStdString();

    SECTION ("set, save, open")
    {
        f.set (synth, "level", "value", -12.0);
        f.set (gain, gainId, "value", -6.0);
        f.set (vstSynth, vstSynthGainId, "normalized", 0.25);
        save (f, path);
    }

    SECTION ("set, play, save (twice), open")
    {
        f.set (synth, "level", "value", -12.0);
        f.set (gain, gainId, "value", -6.0);
        f.set (vstSynth, vstSynthGainId, "normalized", 0.25);
        playBriefly (f);
        save (f, path);
        playBriefly (f);
        save (f, path);
    }

    SECTION ("save, set, play, save: the project is dirty in between and clean after")
    {
        save (f, path);
        f.set (synth, "level", "value", -12.0);
        f.set (gain, gainId, "value", -6.0);
        f.set (vstSynth, vstSynthGainId, "normalized", 0.25);
        CHECK (call (d, "project.get").at ("dirty") == true);
        playBriefly (f);
        save (f, path);
    }

    const auto synthParameters = f.parameters (synth);
    const auto gainParameters = f.parameters (gain);
    const auto vstSynthParameters = f.parameters (vstSynth);

    call (d, "project.open", {{"path", path}});
    pumpMessageLoop (200);
    CHECK (call (d, "project.get").at ("dirty") == false);
    CHECK (f.parameters (synth) == synthParameters);
    CHECK (f.parameters (gain) == gainParameters);
    CHECK (f.parameters (vstSynth) == vstSynthParameters);
    CHECK (f.get (synth, "level").at ("value") == -12.0);
    CHECK (f.get (gain, gainId).at ("value") == -6.0);
    CHECK (std::abs (f.get (vstSynth, vstSynthGainId).at ("normalized").get<double>() - 0.25) < 1e-6);

    // And still renders at the saved level after opening: -6 dB on the gain track.
    playBriefly (f);
    save (f, path);
}

namespace
{
/** A hosted parameter with scripted display texts and text parser (stands in for a VST3 plugin's parameter). */
class FakeHostedParameter final : public juce::AudioProcessorParameter
{
public:
    std::function<juce::String (float)> text;
    std::function<float (const juce::String&)> parse; ///< empty: no text parser (the plugin returns 0)
    juce::String label;
    float value = 0.5f;
    int steps = 0; ///< 0: continuous

    float getValue() const override { return value; }
    void setValue (float newValue) override { value = newValue; }
    float getDefaultValue() const override { return 0.0f; }
    juce::String getName (int) const override { return "Fake"; }
    juce::String getLabel() const override { return label; }
    juce::String getText (float normalized, int) const override { return text (normalized); }
    float getValueForText (const juce::String& t) const override { return parse ? parse (t) : 0.0f; }
    bool isDiscrete() const override { return steps > 0; }
    int getNumSteps() const override { return steps > 0 ? steps : AudioProcessorParameter::getNumSteps(); }
};

bool near (std::optional<float> value, float expected)
{
    return value.has_value() && std::abs (*value - expected) < 1e-6f;
}

bool near (double value, double expected)
{
    return std::abs (value - expected) < 1e-9;
}

/** -60..+12 dB, linear, shown as "-6.0 dB" with label "dB"; parses the leading number. */
void makeLinearGain (FakeHostedParameter& p)
{
    p.label = "dB";
    p.text = [] (float v) { return juce::String (-60.0f + 72.0f * v, 1) + " dB"; };
    p.parse = [] (const juce::String& t) { return (t.getFloatValue() + 60.0f) / 72.0f; };
}

/** 50 Hz .. 15 kHz, logarithmic, shown as "440 Hz" below 1 kHz and "1.2 kHz" above (unit changes in the range). */
double frequencyAt (float v)
{
    return 50.0 * std::pow (300.0, static_cast<double> (v));
}

juce::String frequencyText (float v)
{
    const auto hz = frequencyAt (v);
    return hz < 1000.0 ? juce::String (hz, 0) + " Hz" : juce::String (hz / 1000.0, 1) + " kHz";
}
} // namespace

TEST_CASE ("T-041 review: display texts are split into number, unit and decimals", "[parameters]")
{
    using vibe::model::detail::parseDisplayNumber;
    const auto db = parseDisplayNumber ("-6.0 dB");
    REQUIRE (db.has_value());
    CHECK (near (db->number, -6.0));
    CHECK (db->unit == "dB");
    CHECK (db->decimals == 1);

    const auto hz = parseDisplayNumber ("440Hz");
    REQUIRE (hz.has_value());
    CHECK (near (hz->number, 440.0));
    CHECK (hz->unit == "Hz");
    CHECK (hz->decimals == 0);

    const auto plain = parseDisplayNumber ("  0.125 ");
    REQUIRE (plain.has_value());
    CHECK (near (plain->number, 0.125));
    CHECK (plain->unit.isEmpty());
    CHECK (plain->decimals == 3);

    CHECK (parseDisplayNumber ("50 %")->unit == "%");
    CHECK_FALSE (parseDisplayNumber ("-inf dB").has_value());
    CHECK_FALSE (parseDisplayNumber ("Off").has_value());
    CHECK_FALSE (parseDisplayNumber ("1,5 dB").has_value());
    CHECK_FALSE (parseDisplayNumber ("").has_value());
}

TEST_CASE ("T-041 review: a hosted parameter reports plain values only with one unit over its whole range",
           "[parameters]")
{
    using vibe::model::detail::hostedNormalizedForPlainValue;
    using vibe::model::detail::hostedPlainValues;
    FakeHostedParameter p;

    SECTION ("one unit: plain values and range")
    {
        makeLinearGain (p);
        p.value = 0.75f;
        const auto plain = hostedPlainValues (p);
        REQUIRE (plain.has_value());
        CHECK (near (plain->value, -6.0));
        CHECK (near (plain->min, -60.0));
        CHECK (near (plain->max, 12.0));
        CHECK (plain->unit == "dB");
    }

    SECTION ("\"50 Hz\" .. \"15.0 kHz\": no plain values, a plain value is refused")
    {
        p.label = "Hz";
        p.text = frequencyText;
        p.parse = [] (const juce::String& t)
        { return static_cast<float> (std::log (t.getDoubleValue() / 50.0) / std::log (300.0)); };
        for (const auto current : {0.1f, 0.5f, 0.9f})
        {
            p.value = current;
            INFO ("current " << p.getText (current, 100));
            CHECK_FALSE (hostedPlainValues (p).has_value());
            CHECK_FALSE (hostedNormalizedForPlainValue (p, 30.0).has_value());
        }
    }

    SECTION ("\"1.0 ms\" .. \"2.00 s\": no plain values")
    {
        p.text = [] (float v)
        {
            const auto seconds = 0.001 * std::pow (2000.0, static_cast<double> (v));
            return seconds < 1.0 ? juce::String (seconds * 1000.0, 1) + " ms" : juce::String (seconds, 2) + " s";
        };
        p.value = 0.95f; // seconds
        CHECK_FALSE (hostedPlainValues (p).has_value());
        p.value = 0.1f; // milliseconds
        CHECK_FALSE (hostedPlainValues (p).has_value());
    }

    SECTION ("one suffix that differs from the label: no plain values")
    {
        p.label = "Hz";
        p.text = [] (float v) { return juce::String (1.0 + 14.0 * v, 1) + " kHz"; };
        CHECK_FALSE (hostedPlainValues (p).has_value());
    }

    SECTION ("a number without a suffix and a label: plain values (VST3 texts often omit the unit)")
    {
        p.label = "Hz";
        p.text = [] (float v) { return juce::String (20.0 + 980.0 * v, 0); };
        p.value = 0.0f;
        const auto plain = hostedPlainValues (p);
        REQUIRE (plain.has_value());
        CHECK (near (plain->min, 20.0));
        CHECK (near (plain->max, 1000.0));
        CHECK (plain->unit.isEmpty());
    }

    SECTION ("a minimum shown as \"-inf dB\": no plain values (documented; use normalized)")
    {
        p.label = "dB";
        p.text = [] (float v)
        { return v <= 0.0f ? juce::String ("-inf dB") : juce::String (-60.0f + 72.0f * v, 1) + " dB"; };
        CHECK_FALSE (hostedPlainValues (p).has_value());
    }

    SECTION ("all texts the same number: no range")
    {
        p.text = [] (float) { return juce::String ("1.0"); };
        CHECK_FALSE (hostedPlainValues (p).has_value());
    }
}

TEST_CASE ("T-041 review: a plain value is accepted only if the plugin shows the converted value as requested",
           "[parameters]")
{
    using vibe::model::detail::hostedNormalizedForPlainValue;
    FakeHostedParameter p;
    makeLinearGain (p);

    SECTION ("a working text parser converts, within the display rounding")
    {
        const auto minus6 = hostedNormalizedForPlainValue (p, -6.0);
        REQUIRE (minus6.has_value());
        CHECK (std::abs (*minus6 - 0.75f) < 1e-6f);
        CHECK (hostedNormalizedForPlainValue (p, -6.04).has_value()); // shown as "-6.0 dB"
        CHECK (near (hostedNormalizedForPlainValue (p, 12.0), 1.0f));
        CHECK (near (hostedNormalizedForPlainValue (p, -60.0), 0.0f));
        CHECK (near (static_cast<double> (p.value), 0.5)); // unchanged
    }

    SECTION ("no text parser (returns 0): refused unless 0 happens to be right")
    {
        p.parse = nullptr;
        CHECK_FALSE (hostedNormalizedForPlainValue (p, -6.0).has_value());
        CHECK_FALSE (hostedNormalizedForPlainValue (p, 12.0).has_value());
        CHECK (near (hostedNormalizedForPlainValue (p, -60.0), 0.0f));
    }

    SECTION ("a parser that fails to a default value: refused")
    {
        p.parse = [] (const juce::String&) { return 0.5f; }; // -24 dB
        CHECK_FALSE (hostedNormalizedForPlainValue (p, -6.0).has_value());
    }

    SECTION ("a parser that reads the number in another unit: refused")
    {
        p.label = "s";
        p.text = [] (float v) { return juce::String (0.1 + 1.9 * v, 2) + " s"; }; // 0.10 s .. 2.00 s
        p.parse = [] (const juce::String& t)
        { return static_cast<float> ((t.getDoubleValue() / 1000.0 - 0.1) / 1.9); }; // ms
        CHECK_FALSE (hostedNormalizedForPlainValue (p, 1.0).has_value());
    }

    SECTION ("a discrete parameter rounds to a step")
    {
        p.label = "";
        p.steps = 5; // 0 .. 4
        p.text = [] (float v) { return juce::String (std::round (v * 4.0f), 0); };
        p.parse = [] (const juce::String& t) { return std::round (t.getFloatValue()) / 4.0f; };
        CHECK (near (hostedNormalizedForPlainValue (p, 2.0), 0.5f));
        CHECK (near (hostedNormalizedForPlainValue (p, 2.4), 0.5f));
    }
}

TEST_CASE ("T-041 review: setParameter with a plain value within VibeTestGain's display rounding",
           "[commands][devices][parameters][vst3]")
{
    Fixture f;
    f.addInstrument (f.testSynth);
    const auto gain = f.addEffect (f.testGain);
    const auto id = f.parameterNamed (gain, "Gain").at ("id").get<std::string>();
    const auto changed = f.set (gain, id, "value", -6.04);
    CHECK (changed.at ("text") == "-6.0 dB");
    CHECK (changed.at ("value") == -6.0);
}

TEST_CASE ("T-041 review: restoring the built-in synth's state without a level keeps the property at 0 dB",
           "[devices][parameters]")
{
    Fixture f;
    const auto synth = f.addInstrument ("synth");
    f.set (synth, "level", "value", -12.0);
    const auto location = vibe::model::findDevice (f.edit(), synth);
    REQUIRE (location.has_value());
    auto* plugin = dynamic_cast<vibe::audio::BuiltinSynthPlugin*> (location->plugin);
    REQUIRE (plugin != nullptr);

    plugin->restorePluginStateFromValueTree (juce::ValueTree (tracktion::IDs::PLUGIN));
    CHECK (plugin->state.hasProperty (vibe::audio::BuiltinSynthPlugin::levelDbProperty()));
    CHECK (near (static_cast<double> (plugin->state[vibe::audio::BuiltinSynthPlugin::levelDbProperty()]), 0.0));
    CHECK (f.get (synth, "level").at ("value") == 0.0);
}
