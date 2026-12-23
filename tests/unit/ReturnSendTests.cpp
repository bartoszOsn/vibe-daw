// T-048: return tracks (track.create {kind: "return"}) and sends (send.add, send.setLevel, send.remove).
// AC1: a post-fader send at -6 dB to an empty return raises the master peak by 20*log10(1.501) = 3.53 +- 0.1 dB over
//      the dry track alone (render).
// AC2: a pre-fader send still feeds the return when the track volume is -inf; a post-fader send does not (render).
// AC3: each command is undoable; a send to a non-return track returns invalid_params.
// Also: returns in project.get / mixer.getMeters, mixer and device commands on returns, solo/mute, deleting a return,
// save/open.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <string>
#include <utility>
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

bool isSilent (const juce::AudioBuffer<float>& buffer, int channel)
{
    return juce::exactlyEqual (buffer.getMagnitude (channel, 0, buffer.getNumSamples()), 0.0f);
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

/** 20*log10(1.501): dry + a copy at -6 dB (gain 0.501). */
const double dryPlusMinus6Db = 20.0 * std::log10 (1.0 + std::pow (10.0, -6.0 / 20.0));

/** A new project with audio track "A" holding a 0.5 s mono 440 Hz sine clip at beat 0 (amplitude 0.25, 32-bit
    float WAV). Optionally the test VST3 plugins are scanned into the catalogue first. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string a;
    std::string testGain; // VibeTestGain catalogue id (scanned only if requested)

    explicit Fixture (bool scanTestPlugins = false)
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
        a = addAudioTrack ("A", 440.0);
    }

    std::string addAudioTrack (const std::string& name, double frequency)
    {
        const auto id = createTrack ("audio", name);
        const auto wav = testEngine.tempDir().file (juce::String (name) + ".wav");
        REQUIRE (
            vibe::test::writeWav (wav, vibe::test::sineBuffer (0.5, frequency, renderRate, 1, 0.25f), renderRate, 32));
        call (dispatcher, "clip.importAudio",
              {{"trackId", id}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        return id;
    }

    std::string createTrack (const std::string& kind, const std::string& name = {})
    {
        json params{{"kind", kind}};
        if (!name.empty())
            params["name"] = name;
        return call (dispatcher, "track.create", params).at ("track").at ("id").get<std::string>();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    json project() { return call (dispatcher, "project.get"); }
    std::string projectJson() { return project().dump(); }

    json track (const std::string& id)
    {
        const auto tracks = project().at ("tracks");
        for (const auto& t : tracks)
            if (t.at ("id") == id)
                return t;
        FAIL ("no track " << id);
        return {};
    }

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

    /** Sets VibeTestGain's `gainDb` directly on the hosted plugin (no parameter command yet). -60..+12 dB, linear. */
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

json sendOf (const std::string& returnId, double levelDb, bool preFader)
{
    return json{{"returnTrackId", returnId}, {"levelDb", levelDb}, {"preFader", preFader}};
}
} // namespace

TEST_CASE ("T-048 a return track is a track of kind return without clips, devices or sends", "[sends][tracks]")
{
    Fixture f;
    const auto created = call (f.dispatcher, "track.create", {{"kind", "return"}}).at ("track");
    INFO (created.dump());
    CHECK (created.at ("kind") == "return");
    CHECK (created.at ("name") == "Return 1");
    CHECK (created.at ("clips") == json::array());
    CHECK (created.at ("devices") == json::array()); // the aux return plugin is not a device
    CHECK (created.at ("sends") == json::array());
    CHECK (is (created.at ("volumeDb"), 0.0));
    CHECK (created.at ("muted") == false);
    CHECK (created.at ("soloed") == false);
    CHECK (f.track (f.a).at ("sends") == json::array());

    const auto second = call (f.dispatcher, "track.create", {{"kind", "return"}}).at ("track");
    CHECK (second.at ("name") == "Return 2");
    CHECK (f.project().at ("tracks").size() == 3);

    // Return tracks hold no clips and no instrument.
    const auto returnId = created.at ("id").get<std::string>();
    callExpectingError (f.dispatcher, "clip.createMidi", {{"trackId", returnId}, {"start", 0}, {"length", 4}},
                        ErrorCode::invalidParams);
    callExpectingError (f.dispatcher, "device.addInstrument", {{"trackId", returnId}}, ErrorCode::invalidParams);
    const auto wav = f.testEngine.tempDir().file ("R.wav");
    REQUIRE (vibe::test::writeWav (wav, vibe::test::sineBuffer (0.1, 440.0, renderRate, 1, 0.25f), renderRate, 32));
    callExpectingError (f.dispatcher, "clip.importAudio",
                        {{"trackId", returnId}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}},
                        ErrorCode::invalidParams);
}

TEST_CASE ("T-048 AC1 a post-fader send at -6 dB to an empty return raises the master peak by 3.53 +- 0.1 dB",
           "[sends][render]")
{
    Fixture f;
    const auto dry = f.render ("ac1-dry");
    REQUIRE (peakOf (dry, 0) > 0.2f);

    // An empty return without sends adds nothing.
    const auto returnId = f.createTrack ("return", "Reverb");
    CHECK (maxDifference (f.render ("ac1-return-no-send"), dry) < 1.0e-6f);

    const auto result = call (f.dispatcher, "send.add",
                              {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -6.0}, {"preFader", false}});
    CHECK (result.at ("track").at ("id") == f.a);
    CHECK (result.at ("track").at ("sends") == json::array ({sendOf (returnId, -6.0, false)}));
    CHECK (f.track (f.a).at ("sends") == json::array ({sendOf (returnId, -6.0, false)}));

    const auto wet = f.render ("ac1-send-minus6");
    INFO ("expected +" << dryPlusMinus6Db << " dB");
    checkPeakChange (dry, wet, dryPlusMinus6Db);
    // The wet signal is the dry signal scaled by 1.501 (in phase, no latency).
    for (int channel : {0, 1})
        for (int i = 0; i < wet.getNumSamples(); i += 97)
            CHECK (std::abs (wet.getSample (channel, i) - 1.501187f * dry.getSample (channel, i)) < 1.0e-4f);
}

TEST_CASE ("T-048 AC2 a pre-fader send feeds the return when the track volume is -inf, a post-fader send does not",
           "[sends][render]")
{
    Fixture f;
    const auto dry = f.render ("ac2-dry");
    REQUIRE (peakOf (dry, 0) > 0.2f);
    const auto returnId = f.createTrack ("return");

    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -100}});
    const auto silent = f.render ("ac2-fader-down");
    CHECK (isSilent (silent, 0));
    CHECK (isSilent (silent, 1));

    SECTION ("pre-fader")
    {
        const auto added = call (f.dispatcher, "send.add",
                                 {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", 0}, {"preFader", true}});
        CHECK (added.at ("track").at ("sends") == json::array ({sendOf (returnId, 0.0, true)}));
        // Only the return plays: the dry signal at 0 dB.
        const auto rendered = f.render ("ac2-pre-fader");
        checkPeakChange (dry, rendered, 0.0);
        CHECK (maxDifference (rendered, dry) < 1.0e-5f);

        // Back at 0 dB, the track plays too: dry + send = +6.02 dB.
        call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", 0}});
        checkPeakChange (dry, f.render ("ac2-pre-fader-unity"), 20.0 * std::log10 (2.0));
    }

    SECTION ("post-fader")
    {
        const auto added = call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}});
        CHECK (added.at ("track").at ("sends") == json::array ({sendOf (returnId, 0.0, false)})); // the defaults
        const auto rendered = f.render ("ac2-post-fader");
        CHECK (isSilent (rendered, 0));
        CHECK (isSilent (rendered, 1));

        // The post-fader send follows the fader: at -6 dB, dry + send are both at -6 dB (= 0 dB overall).
        call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -6.0206}});
        checkPeakChange (dry, f.render ("ac2-post-fader-minus6"), 0.0);
    }
}

TEST_CASE ("T-048 sends follow pan only post-fader and stop when the track is muted", "[sends][render]")
{
    Fixture f;
    const auto dry = f.render ("mute-dry");
    const auto returnId = f.createTrack ("return");
    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -6.0}});

    // A muted track sends nothing: everything is silent.
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    const auto muted = f.render ("mute-track-muted");
    CHECK (isSilent (muted, 0));
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", false}});

    // A muted return: only the dry track.
    call (f.dispatcher, "track.setMute", {{"trackId", returnId}, {"muted", true}});
    CHECK (maxDifference (f.render ("mute-return-muted"), dry) < 1.0e-6f);
    call (f.dispatcher, "track.setMute", {{"trackId", returnId}, {"muted", false}});

    // Soloing the sending track keeps the return audible (returns are solo-safe).
    call (f.dispatcher, "track.setSolo", {{"trackId", f.a}, {"soloed", true}});
    checkPeakChange (dry, f.render ("solo-track"), dryPlusMinus6Db);
    call (f.dispatcher, "track.setSolo", {{"trackId", f.a}, {"soloed", false}});

    // Soloing another track silences the sending track and so its send.
    const auto b = f.createTrack ("audio", "B");
    call (f.dispatcher, "track.setSolo", {{"trackId", b}, {"soloed", true}});
    CHECK (isSilent (f.render ("solo-other"), 0));
}

TEST_CASE ("T-048 mixer and device commands work on return tracks", "[sends][render][devices][vst3]")
{
    Fixture f (true);
    const auto dry = f.render ("mixer-dry");
    const auto returnId = f.createTrack ("return");
    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", 0}});
    checkPeakChange (dry, f.render ("mixer-send-0db"), 20.0 * std::log10 (2.0));

    // Return volume -6 dB: the same as a -6 dB send.
    const auto volume = call (f.dispatcher, "mixer.setVolume", {{"trackId", returnId}, {"volumeDb", -6}});
    CHECK (is (volume.at ("track").at ("volumeDb"), -6.0));
    checkPeakChange (dry, f.render ("mixer-return-minus6"), dryPlusMinus6Db);
    call (f.dispatcher, "mixer.setVolume", {{"trackId", returnId}, {"volumeDb", 0}});

    // Return pan hard left: the right channel holds only the dry signal.
    call (f.dispatcher, "mixer.setPan", {{"trackId", returnId}, {"pan", -1}});
    const auto panned = f.render ("mixer-return-left");
    CHECK (std::abs (toDb (peakOf (panned, 1)) - toDb (peakOf (dry, 1))) <= 0.01);
    CHECK (std::abs (toDb (peakOf (panned, 0)) - toDb (peakOf (dry, 0) * (1.0f + std::sqrt (2.0f)))) <= 0.01);
    call (f.dispatcher, "mixer.setPan", {{"trackId", returnId}, {"pan", 0}});

    // An effect on the return (VibeTestGain at -12 dB) processes only the wet signal.
    const auto device =
        call (f.dispatcher, "device.addEffect", {{"trackId", returnId}, {"pluginId", f.testGain}}).at ("device");
    CHECK (f.track (returnId).at ("devices") == json::array ({device}));
    const auto deviceId = device.at ("id").get<std::string>();
    f.setTestGainDb (deviceId, -12.0f);
    checkPeakChange (dry, f.render ("mixer-return-gain"), 20.0 * std::log10 (1.0 + std::pow (10.0, -12.0 / 20.0)));

    // A device added to the sending track goes before its sends (pre-fader sends included).
    const auto second = f.addAudioTrack ("B", 660.0);
    call (f.dispatcher, "send.add", {{"trackId", second}, {"returnTrackId", returnId}, {"preFader", true}});
    call (f.dispatcher, "device.addEffect", {{"trackId", second}, {"pluginId", f.testGain}});
    auto* trackB = dynamic_cast<tracktion::AudioTrack*> (
        tracktion::findTrackForID (f.edit(), tracktion::EditItemID::fromVar (juce::String (second))));
    REQUIRE (trackB != nullptr);
    REQUIRE (trackB->pluginList.size() == 3);
    CHECK (vibe::model::toSchemaDevice (*trackB->pluginList[0]).has_value());
    CHECK (dynamic_cast<tracktion::AuxSendPlugin*> (trackB->pluginList[1]) != nullptr);
    CHECK (trackB->pluginList[2]->getPluginType() == "vibeFader");
    CHECK (f.track (second).at ("sends") == json::array ({sendOf (returnId, 0.0, true)}));

    // Returns are metered like tracks.
    const auto meters = call (f.dispatcher, "mixer.getMeters").at ("tracks");
    bool found = false;
    for (const auto& meter : meters)
        found = found || meter.at ("trackId") == returnId;
    CHECK (found);
}

TEST_CASE ("T-048 AC3 each command is undoable and redoable", "[sends][undo]")
{
    Fixture f;
    const auto returnId = f.createTrack ("return");
    const auto withSend = [&]
    { call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -3}}); };
    const std::vector<std::pair<std::string, json>> commands{
        {"track.create", {{"kind", "return"}}},
        {"send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -6}, {"preFader", true}}},
        {"send.setLevel", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -12.5}}},
        {"send.remove", {{"trackId", f.a}, {"returnTrackId", returnId}}},
        {"track.delete", {{"trackId", returnId}}},
    };

    for (const auto& [method, params] : commands)
    {
        DYNAMIC_SECTION (method)
        {
            if (method == "send.setLevel" || method == "send.remove" || method == "track.delete")
                withSend();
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

TEST_CASE ("T-048 AC3 undo of send commands also restores the render", "[sends][undo][render]")
{
    Fixture f;
    const auto dry = f.render ("undo-dry");
    const auto returnId = f.createTrack ("return");

    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -6}});
    const auto sendMinus6 = f.render ("undo-send-minus6");
    checkPeakChange (dry, sendMinus6, dryPlusMinus6Db);

    call (f.dispatcher, "send.setLevel", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", 0}});
    CHECK (f.track (f.a).at ("sends") == json::array ({sendOf (returnId, 0.0, false)}));
    const auto send0 = f.render ("undo-send-0");
    checkPeakChange (dry, send0, 20.0 * std::log10 (2.0));

    call (f.dispatcher, "edit.undo"); // send.setLevel
    CHECK (f.track (f.a).at ("sends") == json::array ({sendOf (returnId, -6.0, false)}));
    CHECK (maxDifference (f.render ("undo-level-undone"), sendMinus6) < 1.0e-6f);
    call (f.dispatcher, "edit.redo");
    CHECK (maxDifference (f.render ("undo-level-redone"), send0) < 1.0e-6f);

    call (f.dispatcher, "send.remove", {{"trackId", f.a}, {"returnTrackId", returnId}});
    CHECK (f.track (f.a).at ("sends") == json::array());
    CHECK (maxDifference (f.render ("undo-removed"), dry) < 1.0e-6f);
    call (f.dispatcher, "edit.undo"); // send.remove
    CHECK (maxDifference (f.render ("undo-remove-undone"), send0) < 1.0e-6f);

    // Deleting the return removes the send; undo brings both back.
    call (f.dispatcher, "track.delete", {{"trackId", returnId}});
    CHECK (f.track (f.a).at ("sends") == json::array());
    CHECK (maxDifference (f.render ("undo-return-deleted"), dry) < 1.0e-6f);
    call (f.dispatcher, "edit.undo");
    CHECK (f.track (f.a).at ("sends") == json::array ({sendOf (returnId, 0.0, false)}));
    CHECK (maxDifference (f.render ("undo-return-restored"), send0) < 1.0e-6f);
}

TEST_CASE ("T-048 AC3 a send to a non-return track returns invalid_params", "[sends][errors]")
{
    Fixture f;
    const auto returnId = f.createTrack ("return");
    const auto midi = f.createTrack ("midi");
    const auto audio = f.createTrack ("audio");
    const auto before = f.projectJson();
    const auto steps = f.undoSteps();

    for (const auto& target : {audio, midi, f.a, std::string ("master")})
    {
        const auto result = callExpectingError (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", target}},
                                                ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.returnTrackId");
    }
    callExpectingError (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", "999999"}},
                        ErrorCode::trackNotFound);
    callExpectingError (f.dispatcher, "send.add", {{"trackId", "999999"}, {"returnTrackId", returnId}},
                        ErrorCode::trackNotFound);
    // Returns and the master cannot send.
    for (const auto& source : {returnId, std::string ("master")})
    {
        const auto result = callExpectingError (
            f.dispatcher, "send.add", {{"trackId", source}, {"returnTrackId", returnId}}, ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.trackId");
    }
    // Levels outside -100..6 dB (schema).
    callExpectingError (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", 7}},
                        ErrorCode::invalidParams);
    // No send yet.
    callExpectingError (f.dispatcher, "send.setLevel", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", 0}},
                        ErrorCode::invalidParams);
    callExpectingError (f.dispatcher, "send.remove", {{"trackId", f.a}, {"returnTrackId", returnId}},
                        ErrorCode::invalidParams);
    callExpectingError (f.dispatcher, "send.setLevel", {{"trackId", f.a}, {"returnTrackId", audio}, {"levelDb", 0}},
                        ErrorCode::invalidParams);
    CHECK (f.projectJson() == before);
    CHECK (f.undoSteps() == steps);

    // One send per track and return.
    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}});
    callExpectingError (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"preFader", true}},
                        ErrorCode::invalidParams);
}

TEST_CASE ("T-048 setting a send's current level is a no-op without an undo step", "[sends][undo]")
{
    Fixture f;
    const auto returnId = f.createTrack ("return");
    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -6}});
    const auto steps = f.undoSteps();
    call (f.dispatcher, "send.setLevel", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -6}});
    CHECK (f.undoSteps() == steps);
    call (f.dispatcher, "send.setLevel", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -100}});
    CHECK (f.track (f.a).at ("sends") == json::array ({sendOf (returnId, -100.0, false)}));
    CHECK (f.undoSteps() == steps + 1);
}

TEST_CASE ("T-048 return tracks and sends survive save and open", "[sends][project]")
{
    Fixture f;
    const auto first = f.createTrack ("return", "Reverb");
    const auto second = f.createTrack ("return", "Delay");
    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", first}, {"levelDb", -6}});
    call (f.dispatcher, "send.add",
          {{"trackId", f.a}, {"returnTrackId", second}, {"levelDb", -9.5}, {"preFader", true}});
    call (f.dispatcher, "mixer.setVolume", {{"trackId", second}, {"volumeDb", -3}});
    const auto saved = f.project().at ("tracks");
    const auto render = f.render ("save-before");

    const auto path = f.testEngine.tempDir().file ("sends.vibe").getFullPathName().toStdString();
    call (f.dispatcher, "project.save", {{"path", path}});
    call (f.dispatcher, "project.new");
    call (f.dispatcher, "project.open", {{"path", path}});

    CHECK (f.project().at ("tracks") == saved);
    CHECK (maxDifference (f.render ("save-after-open"), render) < 1.0e-6f);

    // A new return after reopening gets its own bus: a send to it does not reach the others.
    const auto third = f.createTrack ("return");
    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", third}, {"levelDb", -100}});
    CHECK (maxDifference (f.render ("save-third-return"), render) < 1.0e-6f);
}
