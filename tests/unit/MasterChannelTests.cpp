// T-049: the master channel (volume, pan and device chain; trackId "master").
// AC1: master volume -6 dB lowers the full-mix peak by 6.0 +- 0.1 dB.
// AC2: VibeTestGain on the master at -12 dB lowers the render by 12.0 +- 0.1 dB.
// AC3: master changes are undoable; the master cannot be deleted or moved (invalid_params).
// AC4: in a new project a 0 dBFS sine on a track at 0 dB / pan 0 renders at 0.0 +- 0.1 dBFS peak, and project.get
//      reports master volume 0 dB.
// Also: master pan, no-op changes, master devices (move/bypass/remove), save/open, projects saved with Tracktion's
// old -3 dB default master volume keep it.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"

#include <catch2/catch_test_macros.hpp>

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
constexpr double renderRate = 48000.0;
constexpr double renderSeconds = 0.25;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    pumpMessageLoop (5);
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

bool is (const json& value, double expected)
{
    return juce::exactlyEqual (value.get<double>(), expected);
}

double toDb (float gain)
{
    return 20.0 * std::log10 (static_cast<double> (gain));
}

float peakOf (const juce::AudioBuffer<float>& buffer, int channel)
{
    return buffer.getMagnitude (channel, 0, buffer.getNumSamples());
}

float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float diff = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    return diff;
}

/** A new project with audio tracks "A" (440 Hz) and "B" (660 Hz), each with a 0.5 s mono sine clip at beat 0
    (amplitude `amplitude`, 32-bit float WAVs so that 1.0 = 0 dBFS is exact). Optionally the test VST3 plugins are
    scanned into the catalogue first. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string a;
    std::string b;
    std::string testGain; // VibeTestGain catalogue id (scanned only if requested)

    explicit Fixture (int trackCount = 2, float amplitude = 0.25f, bool scanTestPlugins = false)
    {
        if (scanTestPlugins)
        {
            const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
            REQUIRE (engineExe.existsAsFile());
            dispatcher.context().pluginScanner().workerExecutable = engineExe;
            const auto scanned = call (dispatcher, "plugins.scan",
                                       {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
            REQUIRE (scanned.at ("failed") == json::array());
            const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
            for (const auto& plugin : plugins)
                if (plugin.at ("name") == "VibeTestGain")
                    testGain = plugin.at ("id").get<std::string>();
            REQUIRE_FALSE (testGain.empty());
        }

        call (dispatcher, "project.new");
        if (trackCount > 0)
            a = addTrack ("A", 440.0, amplitude);
        if (trackCount > 1)
            b = addTrack ("B", 660.0, amplitude);
    }

    std::string addTrack (const std::string& name, double frequency, float amplitude)
    {
        const auto id = call (dispatcher, "track.create", {{"kind", "audio"}, {"name", name}})
                            .at ("track")
                            .at ("id")
                            .get<std::string>();
        const auto wav = testEngine.tempDir().file (juce::String (name) + ".wav");
        REQUIRE (vibe::test::writeWav (wav, vibe::test::sineBuffer (0.5, frequency, renderRate, 1, amplitude),
                                       renderRate, 32));
        call (dispatcher, "clip.importAudio",
              {{"trackId", id}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        return id;
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    json project() { return call (dispatcher, "project.get"); }
    json master() { return project().at ("master"); }
    std::string projectJson() { return project().dump(); }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    /** Renders 0 .. renderSeconds of the master (48 kHz, 32-bit float, block 512). */
    juce::AudioBuffer<float> render (const juce::String& name)
    {
        const auto file = testEngine.tempDir().file (name + ".wav");
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(),
                                          tracktion::TimePosition::fromSeconds (renderSeconds));
        const auto result = vibe::renderToWav (*dispatcher.context().project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        REQUIRE (reader->numChannels == 2);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        pumpMessageLoop (5);
        return buffer;
    }

    /** Sets VibeTestGain's `gainDb` directly on the hosted plugin (no parameter command before T-041). The range is
        -60..+12 dB, linear. */
    void setTestGainDb (const std::string& deviceId, float gainDb)
    {
        const auto location = vibe::model::findDevice (edit(), deviceId);
        REQUIRE (location.has_value());
        tracktion::AutomatableParameter::Ptr parameter;
        for (auto* candidate : location->plugin->getAutomatableParameters())
            if (candidate->getParameterName() == "Gain")
                parameter = candidate;
        REQUIRE (parameter != nullptr);
        parameter->setParameter ((gainDb + 60.0f) / 72.0f, juce::sendNotificationSync);
        pumpMessageLoop();
    }
};

/** Peak change in dB of both channels from `before` to `after` is `expectedDb` +- 0.1. */
void checkPeakChange (const juce::AudioBuffer<float>& before, const juce::AudioBuffer<float>& after, double expectedDb)
{
    for (int channel : {0, 1})
    {
        const auto change = toDb (peakOf (after, channel)) - toDb (peakOf (before, channel));
        INFO ("channel " << channel << " peak change " << change << " dB, expected " << expectedDb);
        CHECK (std::abs (change - expectedDb) <= 0.1);
    }
}
} // namespace

TEST_CASE ("T-049 AC4 a new project reports master volume 0 dB and renders a 0 dBFS sine at 0.0 dBFS peak",
           "[master][render]")
{
    Fixture f (1, 1.0f);

    const auto master = f.master();
    INFO (master.dump());
    CHECK (master.at ("id") == "master");
    CHECK (is (master.at ("volumeDb"), 0.0));
    CHECK (is (master.at ("pan"), 0.0));
    CHECK (master.at ("devices") == json::array());
    const auto track = f.project().at ("tracks").at (0);
    REQUIRE (is (track.at ("volumeDb"), 0.0));
    REQUIRE (is (track.at ("pan"), 0.0));

    const auto rendered = f.render ("zero-dbfs");
    for (int channel : {0, 1})
    {
        const auto peakDb = toDb (peakOf (rendered, channel));
        INFO ("channel " << channel << " peak " << peakDb << " dBFS");
        CHECK (std::abs (peakDb) <= 0.1);
    }
}

TEST_CASE ("T-049 AC1 master volume -6 dB lowers the full-mix peak by 6.0 +- 0.1 dB", "[master][render]")
{
    Fixture f;
    const auto before = f.render ("mix-unity");
    REQUIRE (peakOf (before, 0) > 0.1f);

    const auto result = call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -6}});
    CHECK_FALSE (result.contains ("track"));
    CHECK (is (result.at ("master").at ("volumeDb"), -6.0));
    CHECK (result.at ("master") == f.master());
    // Track faders are untouched.
    const auto tracks = f.project().at ("tracks");
    for (const auto& track : tracks)
        CHECK (is (track.at ("volumeDb"), 0.0));

    checkPeakChange (before, f.render ("mix-minus6"), -6.0);

    // +6 dB raises it by 6 dB; -100 dB (= -inf) silences the master.
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", 6}});
    CHECK (is (f.master().at ("volumeDb"), 6.0));
    checkPeakChange (before, f.render ("mix-plus6"), 6.0);
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -100}});
    CHECK (is (f.master().at ("volumeDb"), -100.0));
    const auto silent = f.render ("mix-silent");
    CHECK (juce::exactlyEqual (silent.getMagnitude (0, silent.getNumSamples()), 0.0f));

    // Back at 0 dB: the original level.
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", 0}});
    CHECK (maxDifference (f.render ("mix-unity-again"), before) < 1.0e-6f);
}

TEST_CASE ("T-049 AC2 VibeTestGain on the master at -12 dB lowers the render by 12.0 +- 0.1 dB",
           "[master][render][devices][vst3]")
{
    Fixture f (2, 0.25f, true);
    const auto before = f.render ("before-gain");
    REQUIRE (peakOf (before, 0) > 0.1f);

    const auto added = call (f.dispatcher, "device.addEffect", {{"trackId", "master"}, {"pluginId", f.testGain}});
    CHECK (added.at ("index") == 0);
    const auto device = added.at ("device");
    CHECK (device.at ("pluginId") == f.testGain);
    CHECK (f.master().at ("devices") == json::array ({device}));
    const auto tracks = f.project().at ("tracks");
    for (const auto& track : tracks)
        CHECK (track.at ("devices") == json::array());

    const auto gainId = device.at ("id").get<std::string>();
    const auto location = vibe::model::findDevice (f.edit(), gainId);
    REQUIRE (location.has_value());
    CHECK (location->trackId == "master");
    CHECK (location->track == nullptr);
    CHECK (location->chain == &f.edit().getMasterPluginList());

    // At its default 0 dB the effect leaves the mix unchanged.
    CHECK (maxDifference (f.render ("gain-0db"), before) < 1.0e-6f);

    f.setTestGainDb (gainId, -12.0f);
    checkPeakChange (before, f.render ("gain-minus12"), -12.0);

    // Bypassed: the mix as before; removed (result trackId "master"): the mix as before.
    call (f.dispatcher, "device.setBypass", {{"deviceId", gainId}, {"bypassed", true}});
    CHECK (f.master().at ("devices").at (0).at ("bypassed") == true);
    CHECK (maxDifference (f.render ("gain-bypassed"), before) < 1.0e-6f);
    call (f.dispatcher, "device.setBypass", {{"deviceId", gainId}, {"bypassed", false}});
    checkPeakChange (before, f.render ("gain-on-again"), -12.0);

    const auto removed = call (f.dispatcher, "device.remove", {{"deviceId", gainId}});
    CHECK (removed == json ({{"removedDeviceId", gainId}, {"trackId", "master"}}));
    CHECK (f.master().at ("devices") == json::array());
    CHECK (maxDifference (f.render ("gain-removed"), before) < 1.0e-6f);

    // Undoing the removal brings the effect back with its setting.
    call (f.dispatcher, "edit.undo");
    CHECK (f.master().at ("devices").size() == 1);
    checkPeakChange (before, f.render ("gain-restored"), -12.0);
}

TEST_CASE ("T-041 the master's devices accept parameters (VibeTestGain on the master via device.setParameter)",
           "[master][render][devices][parameters][vst3]")
{
    Fixture f (2, 0.25f, true);
    const auto before = f.render ("before-parameter");
    REQUIRE (peakOf (before, 0) > 0.1f);

    const auto gainId = call (f.dispatcher, "device.addEffect", {{"trackId", "master"}, {"pluginId", f.testGain}})
                            .at ("device")
                            .at ("id")
                            .get<std::string>();
    std::string parameterId;
    const auto parameters = call (f.dispatcher, "device.listParameters", {{"deviceId", gainId}}).at ("parameters");
    for (const auto& parameter : parameters)
        if (parameter.at ("name") == "Gain")
            parameterId = parameter.at ("id").get<std::string>();
    INFO ("parameters " << parameters.dump());
    REQUIRE_FALSE (parameterId.empty());

    const auto stepsBefore = f.undoSteps();
    const auto changed = call (f.dispatcher, "device.setParameter",
                               {{"deviceId", gainId}, {"parameterId", parameterId}, {"value", -12.0}})
                             .at ("parameter");
    CHECK (is (changed.at ("value"), -12.0));
    CHECK (f.undoSteps() == stepsBefore + 1);
    const auto got = call (f.dispatcher, "device.getParameter", {{"deviceId", gainId}, {"parameterId", parameterId}})
                         .at ("parameter");
    CHECK (got == changed);
    checkPeakChange (before, f.render ("parameter-minus12"), -12.0);

    // Undo restores 0 dB: the mix as before.
    call (f.dispatcher, "edit.undo");
    CHECK (is (call (f.dispatcher, "device.getParameter", {{"deviceId", gainId}, {"parameterId", parameterId}})
                   .at ("parameter")
                   .at ("value"),
               0.0));
    CHECK (maxDifference (f.render ("parameter-undone"), before) < 1.0e-6f);
}

TEST_CASE ("T-049 master devices: order, move, master pan fader stays last, instruments refused",
           "[master][devices][vst3]")
{
    Fixture f (1, 0.25f, true);
    auto& d = f.dispatcher;
    const auto first = call (d, "device.addEffect", {{"trackId", "master"}, {"pluginId", f.testGain}})
                           .at ("device")
                           .at ("id")
                           .get<std::string>();
    call (d, "mixer.setPan", {{"trackId", "master"}, {"pan", 0.5}}); // adds the master's pan fader
    const auto second = call (d, "device.addEffect", {{"trackId", "master"}, {"pluginId", f.testGain}})
                            .at ("device")
                            .at ("id")
                            .get<std::string>();
    const auto front = call (d, "device.addEffect", {{"trackId", "master"}, {"pluginId", f.testGain}, {"index", 0}});
    CHECK (front.at ("index") == 0);
    const auto third = front.at ("device").at ("id").get<std::string>();

    const auto ids = [&f]
    {
        std::vector<std::string> result;
        const auto devices = f.master().at ("devices");
        for (const auto& device : devices)
            result.push_back (device.at ("id").get<std::string>());
        return result;
    };
    CHECK (ids() == std::vector<std::string>{third, first, second});

    const auto moved = call (d, "device.move", {{"deviceId", third}, {"index", 2}});
    CHECK (moved.at ("index") == 2);
    CHECK (ids() == std::vector<std::string>{first, second, third});

    // The pan fader is not a device and stays the last plugin of the master list.
    auto& masterList = f.edit().getMasterPluginList();
    REQUIRE (masterList.size() == 4);
    CHECK (dynamic_cast<vibe::audio::TrackFaderPlugin*> (masterList[3]) != nullptr);

    const auto badIndex =
        callExpectingError (d, "device.addEffect", {{"trackId", "master"}, {"pluginId", f.testGain}, {"index", 4}},
                            ErrorCode::invalidParams);
    CHECK (badIndex.error().data.at ("path") == "params.index");
    const auto instrument = callExpectingError (
        d, "device.addInstrument", {{"trackId", "master"}, {"pluginId", "synth"}}, ErrorCode::invalidParams);
    CHECK (instrument.error().data.at ("path") == "params.trackId");
    CHECK (instrument.error().message.find ("device.addEffect") != std::string::npos);
}

TEST_CASE ("T-049 master pan uses the track pan law", "[master][render]")
{
    Fixture f (1);
    const auto centre = f.render ("pan-centre");
    const auto centrePeak = peakOf (centre, 0);
    REQUIRE (centrePeak > 0.1f);

    const auto result = call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", -1}});
    CHECK (is (result.at ("master").at ("pan"), -1.0));
    CHECK_FALSE (result.contains ("track"));
    CHECK (f.master().at ("devices") == json::array()); // the pan fader is not a device
    CHECK (is (f.project().at ("tracks").at (0).at ("pan"), 0.0));

    const auto left = f.render ("pan-left");
    CHECK ((juce::exactlyEqual (peakOf (left, 1), 0.0f) || toDb (peakOf (left, 1)) < -90.0));
    CHECK (std::abs (toDb (peakOf (left, 0)) - toDb (centrePeak) - 20.0 * std::log10 (std::sqrt (2.0))) <= 0.01);

    call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", 0.5}});
    const auto expected = vibe::audio::TrackFaderPlugin::gainsFor (0.0f, 0.5f);
    const auto half = f.render ("pan-half");
    CHECK (std::abs (toDb (peakOf (half, 0)) - toDb (centrePeak * expected.left)) <= 0.01);
    CHECK (std::abs (toDb (peakOf (half, 1)) - toDb (centrePeak * expected.right)) <= 0.01);
}

TEST_CASE ("T-049 AC3 master changes are undoable and redoable", "[master][undo]")
{
    Fixture f (1, 0.25f, true);
    const std::vector<std::pair<std::string, json>> commands{
        {"mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -12.5}}},
        {"mixer.setPan", {{"trackId", "master"}, {"pan", -0.25}}},
        {"device.addEffect", {{"trackId", "master"}, {"pluginId", "<gain>"}}},
    };

    for (auto [method, params] : commands)
    {
        DYNAMIC_SECTION (method)
        {
            if (params.contains ("pluginId"))
                params["pluginId"] = f.testGain;
            const auto before = f.projectJson();
            const auto steps = f.undoSteps();
            call (f.dispatcher, method, params);
            const auto after = f.projectJson();
            REQUIRE (after != before);
            CHECK (f.undoSteps() == steps + 1);

            call (f.dispatcher, "edit.undo");
            CHECK (f.projectJson() == before);
            call (f.dispatcher, "edit.redo");
            CHECK (f.projectJson() == after);
            call (f.dispatcher, "edit.undo");
            CHECK (f.projectJson() == before);
        }
    }
}

TEST_CASE ("T-049 AC3 undo of master volume and pan also restores the render", "[master][undo][render]")
{
    Fixture f;
    const auto original = f.render ("undo-original");
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -20}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", 0.7}});
    const auto changed = f.render ("undo-changed");
    REQUIRE (maxDifference (changed, original) > 0.1f);

    call (f.dispatcher, "edit.undo");
    call (f.dispatcher, "edit.undo");
    CHECK (is (f.master().at ("volumeDb"), 0.0));
    CHECK (maxDifference (f.render ("undo-undone"), original) < 1.0e-6f);

    call (f.dispatcher, "edit.redo");
    call (f.dispatcher, "edit.redo");
    CHECK (maxDifference (f.render ("undo-redone"), changed) < 1.0e-6f);
}

TEST_CASE ("T-049 AC3 the master cannot be deleted or moved (invalid_params)", "[master][tracks]")
{
    Fixture f;
    const auto before = f.projectJson();
    const auto steps = f.undoSteps();

    for (const auto& [method, params] : std::vector<std::pair<std::string, json>>{
             {"track.delete", {{"trackId", "master"}}},
             {"track.move", {{"trackId", "master"}, {"index", 0}}},
             {"track.move", {{"trackId", "master"}, {"index", 1}}},
             {"track.rename", {{"trackId", "master"}, {"name", "Main"}}},
             {"track.setMute", {{"trackId", "master"}, {"muted", true}}},
             {"track.setSolo", {{"trackId", "master"}, {"soloed", true}}},
         })
    {
        const auto result = callExpectingError (f.dispatcher, method, params, ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.trackId");
        CHECK (result.error().message.find ("master") != std::string::npos);
    }

    CHECK (f.projectJson() == before);
    CHECK (f.undoSteps() == steps);
    CHECK (f.project().at ("tracks").size() == 2); // the master is never in the track list
    CHECK (call (f.dispatcher, "track.list").at ("tracks").size() == 2);
}

TEST_CASE ("T-049 setting the master's current volume or pan is a no-op without an undo step", "[master][undo]")
{
    Fixture f (1);
    const auto before = f.projectJson();
    const auto steps = f.undoSteps();
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", 0}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", 0}});
    CHECK (f.undoSteps() == steps);
    CHECK (f.edit().getMasterPluginList().size() == 0); // no pan fader added for the centre

    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -4.5}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", 0.3}});
    const auto changed = f.projectJson();
    const auto changedSteps = f.undoSteps();
    REQUIRE (changed != before);
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -4.5}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", 0.3}});
    CHECK (f.undoSteps() == changedSteps);
    CHECK (f.projectJson() == changed);
}

TEST_CASE ("T-049 master volume, pan and devices survive save and open", "[master][project][vst3]")
{
    Fixture f (2, 0.25f, true);
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -7.25}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", "master"}, {"pan", -0.4}});
    call (f.dispatcher, "device.addEffect", {{"trackId", "master"}, {"pluginId", f.testGain}});
    const auto saved = f.master();
    const auto render = f.render ("master-before-save");

    const auto path = f.testEngine.tempDir().file ("master.vibe").getFullPathName().toStdString();
    call (f.dispatcher, "project.save", {{"path", path}});
    call (f.dispatcher, "project.new");
    CHECK (is (f.master().at ("volumeDb"), 0.0));
    call (f.dispatcher, "project.open", {{"path", path}});

    CHECK (f.master() == saved);
    CHECK (maxDifference (f.render ("master-after-open"), render) < 1.0e-6f);
}

TEST_CASE ("T-049 a project saved with Tracktion's -3 dB default master volume keeps it", "[master][project]")
{
    Fixture f (1);
    const auto unity = f.render ("old-unity");

    // A project saved before T-049: Tracktion stored its default master volume (-3 dB) in the Edit. Written
    // directly, as Tracktion did when it created the Edit (outside any command).
    auto* master = f.edit().getMasterVolumePlugin().get(); // not kept: the Edit is replaced below
    REQUIRE (master != nullptr);
    master->state.setProperty (tracktion::IDs::volume, tracktion::decibelsToVolumeFaderPosition (-3.0f), nullptr);
    pumpMessageLoop (5);
    CHECK (is (f.master().at ("volumeDb"), -3.0));

    const auto path = f.testEngine.tempDir().file ("old.vibe").getFullPathName().toStdString();
    call (f.dispatcher, "project.save", {{"path", path}});
    call (f.dispatcher, "project.new");
    call (f.dispatcher, "project.open", {{"path", path}});

    CHECK (is (f.master().at ("volumeDb"), -3.0));
    checkPeakChange (unity, f.render ("old-opened"), -3.0);

    // It can be brought to 0 dB like any master volume.
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", 0}});
    CHECK (maxDifference (f.render ("old-at-0db"), unity) < 1.0e-6f);
}
