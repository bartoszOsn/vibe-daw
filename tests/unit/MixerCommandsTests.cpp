// T-047: mixer channel commands (mixer.setVolume, mixer.setPan, track.setMute, track.setSolo).
// AC1: volume -6 dB lowers the rendered peak by 6.0 +- 0.1 dB.
// AC2: pan -1 makes the right channel silent (peak < -90 dBFS).
// AC3: with two tracks, solo on A renders only A; mute on A renders only B (golden tests).
// AC4: each command is undoable (here, and in the T-005 AC3 undo-case table in CommandDispatcherTests.cpp).
// Also: project.get values, the pan law, no-op commands, errors, save/open, tracks without a fader.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

using nlohmann::json;
using vibe::audio::TrackFaderPlugin;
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

/** Exact comparison of a reported number (values are rounded by the engine, so they compare exactly). */
bool is (const json& value, double expected)
{
    return juce::exactlyEqual (value.get<double>(), expected);
}

bool isZero (float value)
{
    return juce::exactlyEqual (value, 0.0f);
}

double toDb (float gain)
{
    return 20.0 * std::log10 (static_cast<double> (gain));
}

float peakOf (const juce::AudioBuffer<float>& buffer, int channel)
{
    return buffer.getMagnitude (channel, 0, buffer.getNumSamples());
}

/** A project with audio tracks "A" (440 Hz) and "B" (660 Hz), each with a 0.5 s mono sine clip (amplitude 0.5) at
    beat 0, so the two tracks are told apart by their content. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string a;
    std::string b;

    explicit Fixture (bool withB = true, bool withA = true)
    {
        call (dispatcher, "project.new");
        if (withA)
            a = addTrack ("A", 440.0);
        if (withB)
            b = addTrack ("B", 660.0);
    }

    std::string addTrack (const std::string& name, double frequency)
    {
        const auto id = call (dispatcher, "track.create", {{"kind", "audio"}, {"name", name}})
                            .at ("track")
                            .at ("id")
                            .get<std::string>();
        const auto wav = testEngine.tempDir().file (juce::String (name) + ".wav");
        REQUIRE (vibe::test::writeSineWav (wav, 0.5, frequency));
        call (dispatcher, "clip.importAudio",
              {{"trackId", id}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        return id;
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    json track (std::size_t index) { return call (dispatcher, "project.get").at ("tracks").at (index); }

    std::string projectJson() { return call (dispatcher, "project.get").dump(); }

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
        REQUIRE (buffer.getNumSamples() == static_cast<int> (std::llround (renderSeconds * renderRate)));
        pumpMessageLoop (5);
        return buffer;
    }
};

/** Largest |a - b| over both channels; the buffers must have the same shape. */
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

/** Writes the left channel (both are identical for centred tracks, checked) as 16-bit mono and compares it with the
    golden (ADR-016: mono goldens where possible). */
void checkGolden (Fixture& f, const juce::AudioBuffer<float>& stereo, const juce::String& goldenName)
{
    for (int i = 0; i < stereo.getNumSamples(); ++i)
        if (!juce::exactlyEqual (stereo.getSample (0, i), stereo.getSample (1, i)))
        {
            INFO ("left and right differ at sample " << i);
            REQUIRE (false);
        }

    juce::AudioBuffer<float> mono (1, stereo.getNumSamples());
    mono.copyFrom (0, 0, stereo, 0, 0, stereo.getNumSamples());
    const auto file =
        f.testEngine.tempDir().file (goldenName.upToLastOccurrenceOf (".", false, false) + "-candidate.wav");
    REQUIRE (vibe::test::writeWav (file, mono, renderRate, 16));
    const auto result = vibe::test::compareWithGolden (file, goldenName);
    if (result.updated)
        WARN (result.message);
    INFO (result.message);
    CHECK (result.passed);
}
} // namespace

TEST_CASE ("T-047 pan law: constant power, unity at the centre, exact at the sides", "[mixer]")
{
    const auto centre = TrackFaderPlugin::gainsFor (0.0f, 0.0f);
    CHECK (juce::exactlyEqual (centre.left, 1.0f));
    CHECK (juce::exactlyEqual (centre.right, 1.0f));

    const auto left = TrackFaderPlugin::gainsFor (0.0f, -1.0f);
    CHECK (left.left == Catch::Approx (std::sqrt (2.0)));
    CHECK (juce::exactlyEqual (left.right, 0.0f));

    const auto right = TrackFaderPlugin::gainsFor (0.0f, 1.0f);
    CHECK (juce::exactlyEqual (right.left, 0.0f));
    CHECK (right.right == Catch::Approx (std::sqrt (2.0)));

    for (const float pan : {-0.75f, -0.3f, 0.1f, 0.5f, 0.9f})
    {
        INFO ("pan " << pan);
        const auto gains = TrackFaderPlugin::gainsFor (0.0f, pan);
        const auto theta = (pan + 1.0) * juce::MathConstants<double>::pi / 4.0;
        CHECK (gains.left == Catch::Approx (std::sqrt (2.0) * std::cos (theta)).epsilon (1e-6));
        CHECK (gains.right == Catch::Approx (std::sqrt (2.0) * std::sin (theta)).epsilon (1e-6));
        // Constant power: left^2 + right^2 = 2 at every position.
        CHECK (gains.left * gains.left + gains.right * gains.right == Catch::Approx (2.0).epsilon (1e-5));
    }

    // Volume: dB to gain, -100 = -inf.
    CHECK (TrackFaderPlugin::gainsFor (-6.0f, 0.0f).left == Catch::Approx (std::pow (10.0, -6.0 / 20.0)));
    CHECK (TrackFaderPlugin::gainsFor (6.0f, 0.0f).right == Catch::Approx (std::pow (10.0, 6.0 / 20.0)));
    CHECK (juce::exactlyEqual (TrackFaderPlugin::gainsFor (-100.0f, 0.0f).left, 0.0f));
    CHECK (juce::exactlyEqual (TrackFaderPlugin::gainsFor (-100.0f, -1.0f).left, 0.0f));
}

TEST_CASE ("T-047 new tracks report 0 dB, centre, not muted, not soloed in project.get", "[mixer]")
{
    Fixture f (false);
    call (f.dispatcher, "track.create", {{"kind", "midi"}});
    for (std::size_t index : {0u, 1u})
    {
        const auto track = f.track (index);
        INFO (track.dump());
        CHECK (is (track.at ("volumeDb"), 0.0));
        CHECK (is (track.at ("pan"), 0.0));
        CHECK_FALSE (track.at ("muted").get<bool>());
        CHECK_FALSE (track.at ("soloed").get<bool>());
        CHECK (track.at ("devices").empty()); // the fader is not a device
    }
}

TEST_CASE ("T-047 AC1 volume -6 dB lowers the rendered peak by 6.0 +- 0.1 dB", "[mixer][render]")
{
    Fixture f (false);
    const auto before = f.render ("unity");
    const auto unityPeak = peakOf (before, 0);
    REQUIRE (unityPeak > 0.1f);

    const auto result = call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -6}});
    CHECK (is (result.at ("track").at ("volumeDb"), -6.0));
    CHECK (is (f.track (0).at ("volumeDb"), -6.0));

    const auto after = f.render ("minus6");
    for (int channel : {0, 1})
    {
        const auto change = toDb (peakOf (after, channel)) - toDb (peakOf (before, channel));
        INFO ("channel " << channel << " peak change " << change << " dB");
        CHECK (std::abs (change - -6.0) <= 0.1);
    }

    // +6 dB raises it by 6 dB; -100 dB (= -inf) silences the track.
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", 6}});
    CHECK (std::abs (toDb (peakOf (f.render ("plus6"), 0)) - toDb (unityPeak) - 6.0) <= 0.1);
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -100}});
    CHECK (is (f.track (0).at ("volumeDb"), -100.0));
    const auto silent = f.render ("minusInf");
    CHECK (isZero (silent.getMagnitude (0, silent.getNumSamples())));

    // Back at 0 dB the render is bit-identical to the original (the fader passes a unity signal through).
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", 0}});
    CHECK (isZero (maxDifference (f.render ("unity-again"), before)));
}

TEST_CASE ("T-047 AC2 pan -1 makes the right channel silent (peak < -90 dBFS)", "[mixer][render]")
{
    Fixture f (false);
    const auto centre = f.render ("centre");
    const auto centrePeak = peakOf (centre, 0);
    REQUIRE (centrePeak > 0.1f);
    CHECK (juce::exactlyEqual (centrePeak, peakOf (centre, 1)));

    const auto result = call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", -1}});
    CHECK (is (result.at ("track").at ("pan"), -1.0));

    const auto left = f.render ("hard-left");
    const auto rightPeak = peakOf (left, 1);
    INFO ("right peak " << rightPeak);
    CHECK ((isZero (rightPeak) || toDb (rightPeak) < -90.0));
    // Constant-power law: the left side is +3.01 dB over the centre.
    CHECK (std::abs (toDb (peakOf (left, 0)) - toDb (centrePeak) - 20.0 * std::log10 (std::sqrt (2.0))) <= 0.01);

    // The mirror image, and an intermediate position follows the documented law.
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", 1}});
    const auto right = f.render ("hard-right");
    CHECK ((isZero (peakOf (right, 0)) || toDb (peakOf (right, 0)) < -90.0));

    call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", 0.5}});
    CHECK (is (f.track (0).at ("pan"), 0.5));
    const auto half = f.render ("half-right");
    const auto expected = TrackFaderPlugin::gainsFor (0.0f, 0.5f);
    CHECK (std::abs (toDb (peakOf (half, 0)) - toDb (centrePeak * expected.left)) <= 0.01);
    CHECK (std::abs (toDb (peakOf (half, 1)) - toDb (centrePeak * expected.right)) <= 0.01);
}

TEST_CASE ("T-047 AC3 with two tracks, solo on A renders only A (golden)", "[mixer][render][golden]")
{
    juce::AudioBuffer<float> onlyA;
    {
        Fixture alone (false);
        onlyA = alone.render ("only-a");
    }

    Fixture f;
    const auto both = f.render ("both");
    REQUIRE (maxDifference (both, onlyA) > 0.1f); // B is audible in the full mix

    const auto result = call (f.dispatcher, "track.setSolo", {{"trackId", f.a}, {"soloed", true}});
    CHECK (result.at ("track").at ("soloed").get<bool>());
    CHECK_FALSE (f.track (1).at ("soloed").get<bool>());

    const auto soloA = f.render ("solo-a");
    CHECK (isZero (maxDifference (soloA, onlyA))); // exactly the render of a project with track A alone
    checkGolden (f, soloA, "mixer-solo-a-440hz-mono-16bit.wav");

    // Soloing B as well plays both again; a soloed and muted track stays silent.
    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", true}});
    CHECK (isZero (maxDifference (f.render ("solo-both"), both)));
    call (f.dispatcher, "track.setMute", {{"trackId", f.b}, {"muted", true}});
    CHECK (isZero (maxDifference (f.render ("solo-both-b-muted"), onlyA)));
}

TEST_CASE ("T-047 AC3 with two tracks, mute on A renders only B (golden)", "[mixer][render][golden]")
{
    juce::AudioBuffer<float> onlyB;
    {
        Fixture alone (true, false);
        onlyB = alone.render ("only-b");
    }

    Fixture f;
    const auto result = call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    CHECK (result.at ("track").at ("muted").get<bool>());
    CHECK_FALSE (f.track (1).at ("muted").get<bool>());

    const auto muteA = f.render ("mute-a");
    CHECK (isZero (maxDifference (muteA, onlyB))); // exactly the render of a project with track B alone
    checkGolden (f, muteA, "mixer-mute-a-660hz-mono-16bit.wav");

    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", false}});
    CHECK (isZero (maxDifference (f.render ("unmuted"), f.render ("unmuted-2"))));
    CHECK (maxDifference (f.render ("unmuted-3"), muteA) > 0.1f);
}

TEST_CASE ("T-047 AC4 each mixer command is undoable and redoable", "[mixer][undo]")
{
    Fixture f;
    const std::vector<std::pair<std::string, json>> commands{
        {"mixer.setVolume", {{"trackId", "B"}, {"volumeDb", -12.5}}},
        {"mixer.setPan", {{"trackId", "B"}, {"pan", -0.25}}},
        {"track.setMute", {{"trackId", "B"}, {"muted", true}}},
        {"track.setSolo", {{"trackId", "B"}, {"soloed", true}}},
    };

    for (auto [method, params] : commands)
    {
        DYNAMIC_SECTION (method)
        {
            params["trackId"] = f.b;
            const auto before = f.projectJson();
            call (f.dispatcher, method, params);
            const auto after = f.projectJson();
            REQUIRE (after != before);

            call (f.dispatcher, "edit.undo");
            CHECK (f.projectJson() == before);
            call (f.dispatcher, "edit.redo");
            CHECK (f.projectJson() == after);
            call (f.dispatcher, "edit.undo");
            CHECK (f.projectJson() == before);
        }
    }
}

TEST_CASE ("T-047 AC4 undo of mute and volume also restores the render", "[mixer][undo][render]")
{
    Fixture f;
    const auto original = f.render ("original");
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.b}, {"volumeDb", -20}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.b}, {"pan", 0.7}});
    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", true}});
    REQUIRE (maxDifference (f.render ("changed"), original) > 0.1f);

    for (int i = 0; i < 4; ++i)
        call (f.dispatcher, "edit.undo");
    CHECK (isZero (maxDifference (f.render ("undone"), original)));
}

TEST_CASE ("T-047 setting the current value is a no-op without an undo step", "[mixer][undo]")
{
    Fixture f;
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -3}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", 0.25}});
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    call (f.dispatcher, "track.setSolo", {{"trackId", f.a}, {"soloed", true}});

    auto& undoManager = f.dispatcher.context().project()->undoManager();
    const auto steps = undoManager.getUndoDescriptions().size();
    const auto before = f.projectJson();

    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -3}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", 0.25}});
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    call (f.dispatcher, "track.setSolo", {{"trackId", f.a}, {"soloed", true}});
    // Defaults on the other track.
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.b}, {"volumeDb", 0}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.b}, {"pan", 0}});
    call (f.dispatcher, "track.setMute", {{"trackId", f.b}, {"muted", false}});
    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", false}});

    CHECK (undoManager.getUndoDescriptions().size() == steps);
    CHECK (f.projectJson() == before);
}

TEST_CASE ("T-047 mixer commands reject unknown tracks and out-of-range values", "[mixer]")
{
    Fixture f (false);
    const auto before = f.projectJson();

    for (const auto& [method, params] :
         std::vector<std::pair<std::string, json>>{{"mixer.setVolume", {{"trackId", "nope"}, {"volumeDb", 0}}},
                                                   {"mixer.setPan", {{"trackId", "nope"}, {"pan", 0}}},
                                                   {"track.setMute", {{"trackId", "nope"}, {"muted", true}}},
                                                   {"track.setSolo", {{"trackId", "nope"}, {"soloed", true}}}})
    {
        const auto result = callExpectingError (f.dispatcher, method, params, ErrorCode::trackNotFound);
        CHECK (result.error().data.at ("trackId").get<std::string>() == "nope");
    }

    const auto invalid = [&f] (const std::string& method, const json& params, const std::string& path)
    {
        const auto result = callExpectingError (f.dispatcher, method, params, ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path").get<std::string>() == path);
    };
    invalid ("mixer.setVolume", {{"trackId", f.a}, {"volumeDb", 6.5}}, "params.volumeDb");
    invalid ("mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -101}}, "params.volumeDb");
    invalid ("mixer.setVolume", {{"trackId", f.a}}, "params"); // missing required property
    invalid ("mixer.setPan", {{"trackId", f.a}, {"pan", 1.01}}, "params.pan");
    invalid ("mixer.setPan", {{"trackId", f.a}, {"pan", -2}}, "params.pan");
    invalid ("track.setMute", {{"trackId", f.a}, {"muted", "yes"}}, "params.muted");
    invalid ("track.setSolo", {{"trackId", f.a}}, "params");

    CHECK (f.projectJson() == before);
}

TEST_CASE ("T-047 mixer values survive save and open", "[mixer][project]")
{
    Fixture f;
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -7.25}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", -0.4}});
    call (f.dispatcher, "track.setMute", {{"trackId", f.b}, {"muted", true}});
    call (f.dispatcher, "track.setSolo", {{"trackId", f.a}, {"soloed", true}});
    const auto saved = call (f.dispatcher, "project.get").at ("tracks");
    const auto render = f.render ("before-save");

    const auto path = f.testEngine.tempDir().file ("mix.vibe").getFullPathName().toStdString();
    call (f.dispatcher, "project.save", {{"path", path}});
    call (f.dispatcher, "project.new");
    call (f.dispatcher, "project.open", {{"path", path}});

    const auto opened = call (f.dispatcher, "project.get");
    CHECK (opened.at ("tracks") == saved);
    CHECK (isZero (maxDifference (f.render ("after-open"), render)));
}

TEST_CASE ("T-047 a track without a fader (older project) gets one on the first volume or pan change", "[mixer][undo]")
{
    Fixture f (false);
    auto* track = vibe::model::findTrack (f.edit(), f.a);
    REQUIRE (track != nullptr);
    auto* fader = vibe::model::findFader (*track);
    REQUIRE (fader != nullptr);
    CHECK (track->pluginList.indexOf (fader) == track->pluginList.size() - 1); // last plugin

    // Simulate a project saved before T-047: remove the fader outside the undo history.
    fader->state.getParent().removeChild (fader->state, nullptr);
    pumpMessageLoop();
    auto& undoManager = f.dispatcher.context().project()->undoManager();
    const auto steps = undoManager.getUndoDescriptions().size();
    REQUIRE (vibe::model::findFader (*track) == nullptr);

    const auto before = f.projectJson();
    CHECK (is (f.track (0).at ("volumeDb"), 0.0));
    const auto unity = f.render ("no-fader");

    // Defaults stay no-ops (no fader is added for them).
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", 0}});
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", 0}});
    CHECK (vibe::model::findFader (*track) == nullptr);
    CHECK (undoManager.getUndoDescriptions().size() == steps);

    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -6}});
    REQUIRE (vibe::model::findFader (*track) != nullptr);
    CHECK (is (f.track (0).at ("volumeDb"), -6.0));
    CHECK (std::abs (toDb (peakOf (f.render ("added-fader"), 0)) - toDb (peakOf (unity, 0)) + 6.0) <= 0.1);

    call (f.dispatcher, "edit.undo"); // one step removes the fader again
    CHECK (vibe::model::findFader (*track) == nullptr);
    CHECK (f.projectJson() == before);
}

TEST_CASE ("T-047 the instrument stays before the fader", "[mixer][devices]")
{
    Fixture f (false);
    const auto midi = call (f.dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (f.dispatcher, "device.addInstrument", {{"trackId", midi}});
    call (f.dispatcher, "device.addInstrument", {{"trackId", midi}}); // replace in place

    auto* track = vibe::model::findTrack (f.edit(), midi);
    REQUIRE (track != nullptr);
    REQUIRE (track->pluginList.size() == 2);
    CHECK (track->pluginList[0]->isSynth());
    CHECK (dynamic_cast<TrackFaderPlugin*> (track->pluginList[1]) != nullptr);
}
