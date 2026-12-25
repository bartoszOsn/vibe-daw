// T-077: automation commands (automation.listTargets, automation.get, automation.setPoints, automation.removePoints,
// automation.setEnabled).
// AC1: volume automation from -inf to 0 dB over one bar renders levels within +-0.5 dB of the expected curve at four
//      checkpoints.
// AC2: automating VibeTestGain.gainDb changes the render as expected (golden test).
// AC3: each command is undoable (here, and in the T-005 AC3 undo-case table in CommandDispatcherTests.cpp);
//      automation survives save/open.
// Also: targets, value units, range replacement, project.get summary, errors, tempo changes, master and sends.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Project.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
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
constexpr double sineHz = 1000.0;
constexpr double sineAmplitude = 0.5; // sineBuffer's default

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

std::string errorPath (const CommandResult& result)
{
    return result.error().data.value ("path", std::string());
}

json point (double beat, double value, double curve = 0.0)
{
    return json{{"beat", beat}, {"value", value}, {"curve", curve}};
}

std::string catalogueId (CommandDispatcher& dispatcher, const std::string& name)
{
    const auto plugins = call (dispatcher, "plugins.list");
    for (const auto& plugin : plugins.at ("plugins"))
        if (plugin.at ("name") == name)
            return plugin.at ("id").get<std::string>();
    FAIL ("no plugin " << name);
    return {};
}

juce::AudioBuffer<float> readWav (const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    REQUIRE (reader->numChannels == 2);
    juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

/** Project with an audio track "A" holding a 3 s 1 kHz sine clip (amplitude 0.5) at beat 0 (120 BPM). */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string a;

    Fixture()
    {
        call (dispatcher, "project.new");
        a = call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "A"}})
                .at ("track")
                .at ("id")
                .get<std::string>();
        const auto wav = testEngine.tempDir().file ("sine.wav");
        REQUIRE (vibe::test::writeSineWav (wav, 3.0, sineHz));
        call (dispatcher, "clip.importAudio",
              {{"trackId", a}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
    }

    json project() { return call (dispatcher, "project.get"); }

    json track (const std::string& id)
    {
        const auto state = project();
        for (const auto& track : state.at ("tracks"))
            if (track.at ("id") == id)
                return track;
        FAIL ("no track " << id);
        return {};
    }

    json lane (const std::string& trackId, const std::string& target)
    {
        return call (dispatcher, "automation.get", {{"trackId", trackId}, {"target", target}}).at ("lane");
    }

    json setPoints (const std::string& trackId, const std::string& target, const json& points,
                    std::optional<double> start = {}, std::optional<double> end = {})
    {
        json params{{"trackId", trackId}, {"target", target}, {"points", points}};
        if (start)
            params["start"] = *start;
        if (end)
            params["end"] = *end;
        return call (dispatcher, "automation.setPoints", params).at ("lane");
    }

    /** Renders 0 .. `seconds` of the master (48 kHz, 32-bit float, block 512). */
    juce::AudioBuffer<float> render (const juce::String& name, double seconds)
    {
        const auto file = testEngine.tempDir().file (name + ".wav");
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds));
        const auto result = vibe::renderToWav (*dispatcher.context().project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        pumpMessageLoop (5);
        return readWav (file);
    }
};

/** RMS of channel 0 over [centre - 5 ms, centre + 5 ms). */
double rmsAround (const juce::AudioBuffer<float>& buffer, double centreSeconds)
{
    const auto first = static_cast<int> (std::llround ((centreSeconds - 0.005) * renderRate));
    const auto count = static_cast<int> (std::llround (0.01 * renderRate));
    return static_cast<double> (buffer.getRMSLevel (0, first, count));
}

/** RMS over the same window of the source sine multiplied by `gainAt(seconds)` sample by sample. */
template <typename GainAt>
double expectedRmsAround (double centreSeconds, GainAt&& gainAt)
{
    const auto first = static_cast<int> (std::llround ((centreSeconds - 0.005) * renderRate));
    const auto count = static_cast<int> (std::llround (0.01 * renderRate));
    double sum = 0.0;
    for (int i = first; i < first + count; ++i)
    {
        const auto t = i / renderRate;
        const auto sample = sineAmplitude * std::sin (juce::MathConstants<double>::twoPi * sineHz * t) * gainAt (t);
        sum += sample * sample;
    }
    return std::sqrt (sum / count);
}

double toDb (double gain)
{
    return 20.0 * std::log10 (gain);
}

double maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    double diff = 0.0;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, static_cast<double> (std::abs (a.getSample (ch, i) - b.getSample (ch, i))));
    return diff;
}

json undo (CommandDispatcher& d, const std::string& description)
{
    const auto result = call (d, "edit.undo");
    CHECK (result == json ({{"applied", true}, {"description", description}}));
    return result;
}
} // namespace

TEST_CASE ("T-077 AC1 volume automation from -inf to 0 dB over one bar renders within 0.5 dB of the curve at 4 "
           "checkpoints",
           "[automation][render]")
{
    Fixture f;
    const auto lane = f.setPoints (f.a, "volume", json::array ({point (0, -100), point (4, 0)}));
    CHECK (lane.at ("points") == json::array ({point (0, -100), point (4, 0)}));
    CHECK (lane.at ("unit") == "dB");
    CHECK (lane.at ("enabled") == true);

    const auto rendered = f.render ("volume-ramp", 2.5);

    // The documented curve (AutomationLane): a straight line on the fader scale, position = e^((dB - 6) / 20), from
    // position 0 (-inf) at beat 0 to position e^(-0.3) (0 dB) at beat 4. So dB(beat) = 20 ln(beat / 4): -27.7 dB at
    // beat 1, -13.9 at beat 2, -5.8 at beat 3, -1.3 at beat 3.75. 120 BPM: beat = 2 * seconds.
    const auto gainAt = [] (double seconds)
    {
        const auto beat = std::clamp (2.0 * seconds, 0.0, 4.0);
        return beat <= 0.0 ? 0.0 : std::pow (10.0, 20.0 * std::log (beat / 4.0) / 20.0);
    };
    for (const double beat : {1.0, 2.0, 3.0, 3.75})
    {
        const auto seconds = beat / 2.0;
        const auto measuredDb = toDb (rmsAround (rendered, seconds));
        const auto expectedDb = toDb (expectedRmsAround (seconds, gainAt));
        INFO ("beat " << beat << ": measured " << measuredDb << " dB, expected " << expectedDb << " dB");
        CHECK (std::abs (measuredDb - expectedDb) <= 0.5);
    }

    // Before the ramp starts the track is silent; after the last point it stays at 0 dB.
    CHECK (rendered.getMagnitude (0, 0, 48) < 1.0e-4f);
    CHECK (toDb (rmsAround (rendered, 2.25)) == Catch::Approx (toDb (sineAmplitude / std::sqrt (2.0))).margin (0.05));

    // Left and right are the same (centred track).
    for (int i = 0; i < rendered.getNumSamples(); i += 97)
        REQUIRE (juce::exactlyEqual (rendered.getSample (0, i), rendered.getSample (1, i)));
}

TEST_CASE ("T-077 AC1 disabled volume automation leaves the fader value; re-enabled it plays again",
           "[automation][render]")
{
    Fixture f;
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -6}});
    const auto plain = f.render ("plain", 0.5);

    f.setPoints (f.a, "volume", json::array ({point (0, -100), point (4, 0)}));
    const auto automated = f.render ("automated", 0.5);
    CHECK (maxDifference (plain, automated) > 0.1);
    // project.get keeps the fader value of the track (automation does not change it).
    CHECK (f.track (f.a).at ("volumeDb") == -6.0);

    const auto off =
        call (f.dispatcher, "automation.setEnabled", {{"trackId", f.a}, {"target", "volume"}, {"enabled", false}});
    CHECK (off.at ("lane").at ("enabled") == false);
    CHECK (off.at ("lane").at ("points").size() == 2);
    const auto disabled = f.render ("disabled", 0.5);
    CHECK (maxDifference (plain, disabled) < 1.0e-6);

    call (f.dispatcher, "automation.setEnabled", {{"trackId", f.a}, {"target", "volume"}, {"enabled", true}});
    const auto again = f.render ("again", 0.5);
    CHECK (maxDifference (automated, again) < 1.0e-6);
}

// Review finding 5: at a loop wrap (a block that does not continue where the previous one ended) the automated gain
// ramps from the gain last applied instead of jumping to the curve's value.
TEST_CASE ("T-077 automated fader gain does not jump when a block does not continue the previous one",
           "[automation][render]")
{
    Fixture f;
    f.setPoints (f.a, "volume", json::array ({point (0, -100), point (4, 0)}));
    auto& edit = f.dispatcher.context().project()->edit();
    auto* track = vibe::model::findTrack (edit, f.a);
    REQUIRE (track != nullptr);
    auto* fader = vibe::model::findFader (*track);
    REQUIRE (fader != nullptr);
    REQUIRE (fader->volumeParameter().isAutomationActive());

    constexpr int blockSize = 480; // 10 ms at 48 kHz
    fader->initialise ({tracktion::TimePosition(), renderRate, blockSize});
    juce::AudioBuffer<float> buffer (2, blockSize);
    // Processes one block of ones from `startSeconds` as Tracktion does (parameter at the block start first).
    const auto process = [&] (double startSeconds)
    {
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), 1.0f, blockSize);
        const auto start = tracktion::TimePosition::fromSeconds (startSeconds);
        const tracktion::TimeRange range (start, tracktion::TimeDuration::fromSeconds (blockSize / renderRate));
        fader->volumeParameter().updateFromAutomationSources (start);
        const tracktion::PluginRenderContext context (&buffer, juce::AudioChannelSet::stereo(), 0, blockSize, nullptr,
                                                      0.0, range, true, false, false, false);
        fader->applyToBuffer (context);
        return std::pair{buffer.getSample (0, 0), buffer.getSample (0, blockSize - 1)};
    };
    // Gain of the curve (AC1): dB = 20 ln(beat / 4), so gain = (beat / 4)^ln(10), at 120 BPM.
    const auto curveGain = [] (double seconds)
    { return std::pow (std::min (1.0, 2.0 * seconds / 4.0), std::log (10.0)); };

    // Contiguous blocks (1.5 s .. 1.52 s) follow the curve.
    const auto [first, firstEnd] = process (1.5);
    CHECK (first == Catch::Approx (curveGain (1.5)).margin (1.0e-3));
    const auto [second, secondEnd] = process (1.5 + blockSize / renderRate);
    CHECK (second == Catch::Approx (firstEnd).margin (2.0e-3));
    CHECK (secondEnd == Catch::Approx (curveGain (1.52)).margin (1.0e-3));

    // Loop wrap to 0.1 s (curve gain 0.0011): the block ramps from the last gain (0.53) to the curve's value at its
    // end.
    const auto [wrapped, wrappedEnd] = process (0.1);
    CHECK (wrapped == Catch::Approx (secondEnd).margin (2.0e-3));
    // (A linear ramp: its last sample is 1/480 of the way from the end value back to the start value.)
    CHECK (wrappedEnd == Catch::Approx (curveGain (0.11) + (wrapped - curveGain (0.11)) / blockSize).margin (1.0e-4));
    // The following block continues normally.
    const auto [next, nextEnd] = process (0.11);
    CHECK (next == Catch::Approx (wrappedEnd).margin (2.0e-3));
    CHECK (nextEnd == Catch::Approx (curveGain (0.12)).margin (1.0e-3));
    fader->deinitialise();
}

TEST_CASE ("T-077 pan automation and a single point hold a constant value", "[automation][render]")
{
    Fixture f;
    // One point: the pan is -1 everywhere (right channel silent).
    f.setPoints (f.a, "pan", json::array ({point (2, -1)}));
    const auto left = f.render ("pan-left", 0.5);
    CHECK (left.getMagnitude (1, 0, left.getNumSamples()) < 1.0e-6f);
    CHECK (left.getMagnitude (0, 0, left.getNumSamples()) > 0.5f);

    // Removing all points restores the centre.
    const auto removed = call (f.dispatcher, "automation.removePoints", {{"trackId", f.a}, {"target", "pan"}});
    CHECK (removed.at ("lane").at ("points") == json::array());
    const auto centre = f.render ("pan-centre", 0.5);
    for (int i = 0; i < centre.getNumSamples(); i += 101)
        REQUIRE (juce::exactlyEqual (centre.getSample (0, i), centre.getSample (1, i)));
}

TEST_CASE ("T-077 automation.listTargets lists volume, pan, sends and device parameters", "[automation]")
{
    Fixture f;
    const auto returnId =
        call (f.dispatcher, "track.create", {{"kind", "return"}}).at ("track").at ("id").get<std::string>();
    call (f.dispatcher, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}});
    const auto midi = call (f.dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    const auto synth =
        call (f.dispatcher, "device.addInstrument", {{"trackId", midi}}).at ("device").at ("id").get<std::string>();

    const auto targets = call (f.dispatcher, "automation.listTargets", {{"trackId", f.a}}).at ("targets");
    REQUIRE (targets.size() == 3);
    CHECK (targets[0] == json ({{"target", "volume"},
                                {"kind", "volume"},
                                {"name", "Volume"},
                                {"unit", "dB"},
                                {"minValue", -100.0},
                                {"maxValue", 6.0},
                                {"pointCount", 0},
                                {"enabled", true}}));
    CHECK (targets[1].at ("target") == "pan");
    CHECK (targets[1].at ("minValue") == -1.0);
    CHECK (targets[2].at ("target") == "send:" + returnId);
    CHECK (targets[2].at ("kind") == "send");
    CHECK (targets[2].at ("returnTrackId") == returnId);

    const auto midiTargets = call (f.dispatcher, "automation.listTargets", {{"trackId", midi}}).at ("targets");
    REQUIRE (midiTargets.size() == 2 + 22); // the synth's 22 parameters (T-128), level first
    CHECK (midiTargets[2].at ("target") == "device:" + synth + ":level");
    CHECK (midiTargets[2].at ("kind") == "deviceParameter");
    CHECK (midiTargets[2].at ("unit") == "normalized");
    CHECK (midiTargets[2].at ("deviceId") == synth);
    CHECK (midiTargets[2].at ("parameterId") == "level");
    CHECK (midiTargets[2].at ("name") == "Synth: Level");

    // The master: volume, pan and its devices; no sends.
    const auto master = call (f.dispatcher, "automation.listTargets", {{"trackId", "master"}}).at ("targets");
    REQUIRE (master.size() == 2);
    CHECK (master[0].at ("target") == "volume");

    callExpectingError (f.dispatcher, "automation.listTargets", {{"trackId", "999999"}}, ErrorCode::trackNotFound);
}

TEST_CASE ("T-077 automation.setPoints replaces the points in its range and reports them in project.get",
           "[automation]")
{
    Fixture f;
    CHECK (f.track (f.a).at ("automation") == json::array());

    f.setPoints (f.a, "volume", json::array ({point (0, -6), point (4, 0), point (8, -12), point (12, -3)}));

    // Default range = first..last given point: only the points from beat 4 to 8 are replaced.
    auto lane = f.setPoints (f.a, "volume", json::array ({point (6, -20, 0.5), point (5, -10)}));
    CHECK (lane.at ("points") == json::array ({point (0, -6), point (4, 0), point (5, -10), point (6, -20, 0.5),
                                               point (8, -12), point (12, -3)}));

    // An explicit range; an empty point list with start and end clears it.
    lane = f.setPoints (f.a, "volume", json::array(), 4.0, 8.0);
    CHECK (lane.at ("points") == json::array ({point (0, -6), point (12, -3)}));

    // Two points at the same beat make a jump and keep their order.
    lane = f.setPoints (f.a, "volume", json::array ({point (6, -100), point (6, 6)}));
    CHECK (lane.at ("points") == json::array ({point (0, -6), point (6, -100), point (6, 6), point (12, -3)}));

    const auto summary = f.track (f.a).at ("automation");
    REQUIRE (summary.size() == 1);
    CHECK (summary[0].at ("target") == "volume");
    CHECK (summary[0].at ("enabled") == true);
    CHECK (summary[0].at ("pointCount") == 4);
    const auto hash = summary[0].at ("pointsHash").get<std::string>();
    CHECK (hash.size() == 16);

    // Writing the same points again changes nothing and adds no undo step.
    const auto historyBefore = call (f.dispatcher, "edit.getHistory");
    f.setPoints (f.a, "volume", json::array ({point (6, -100), point (6, 6)}));
    CHECK (call (f.dispatcher, "edit.getHistory") == historyBefore);
    CHECK (f.track (f.a).at ("automation")[0].at ("pointsHash") == hash);

    // removePoints with a range.
    const auto removed = call (f.dispatcher, "automation.removePoints",
                               {{"trackId", f.a}, {"target", "volume"}, {"start", 5}, {"end", 7}});
    CHECK (removed.at ("lane").at ("points") == json::array ({point (0, -6), point (12, -3)}));
    CHECK (f.track (f.a).at ("automation")[0].at ("pointsHash") != hash);
}

TEST_CASE ("T-077 automation commands reject invalid targets, values and ranges", "[automation]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto before = f.project();

    CHECK (errorPath (callExpectingError (d, "automation.get", {{"trackId", f.a}, {"target", "volumes"}},
                                          ErrorCode::invalidParams)) == "params.target");
    CHECK (errorPath (callExpectingError (d, "automation.setPoints",
                                          {{"trackId", f.a}, {"target", "device:1:level"}, {"points", {point (0, 0)}}},
                                          ErrorCode::invalidParams)) == "params.target");
    callExpectingError (d, "automation.get", {{"trackId", "42"}, {"target", "volume"}}, ErrorCode::trackNotFound);
    // The master has no sends.
    callExpectingError (d, "automation.get", {{"trackId", "master"}, {"target", "send:" + f.a}},
                        ErrorCode::invalidParams);

    CHECK (errorPath (callExpectingError (d, "automation.setPoints",
                                          {{"trackId", f.a}, {"target", "volume"}, {"points", {point (0, 7)}}},
                                          ErrorCode::invalidParams)) == "params.points[0].value");
    CHECK (
        errorPath (callExpectingError (d, "automation.setPoints",
                                       {{"trackId", f.a}, {"target", "pan"}, {"points", {point (0, 0), point (1, -2)}}},
                                       ErrorCode::invalidParams)) == "params.points[1].value");
    CHECK (errorPath (callExpectingError (d, "automation.setPoints",
                                          {{"trackId", f.a}, {"target", "pan"}, {"points", {point (0, 0, 1.5)}}},
                                          ErrorCode::invalidParams))
               .rfind ("params.points[0].curve", 0) == 0);
    CHECK (errorPath (callExpectingError (d, "automation.setPoints",
                                          {{"trackId", f.a}, {"target", "pan"}, {"points", json::array()}},
                                          ErrorCode::invalidParams)) == "params.points");
    CHECK (errorPath (callExpectingError (
               d, "automation.setPoints",
               {{"trackId", f.a}, {"target", "pan"}, {"points", {point (5, 0)}}, {"start", 0}, {"end", 4}},
               ErrorCode::invalidParams)) == "params.points[0].beat");
    CHECK (errorPath (callExpectingError (
               d, "automation.setPoints",
               {{"trackId", f.a}, {"target", "pan"}, {"points", json::array()}, {"start", 4}, {"end", 2}},
               ErrorCode::invalidParams)) == "params.end");
    CHECK (errorPath (callExpectingError (d, "automation.setEnabled",
                                          {{"trackId", f.a}, {"target", "volume"}, {"enabled", false}},
                                          ErrorCode::invalidParams)) == "params.target");

    json many = json::array();
    for (int i = 0; i <= 10000; ++i)
        many.push_back (point (i * 0.001, 0));
    const auto tooMany =
        callExpectingError (d, "automation.setPoints", {{"trackId", f.a}, {"target", "volume"}, {"points", many}},
                            ErrorCode::limitExceeded);
    CHECK (tooMany.error().data.at ("what") == "automationPoints");

    CHECK (f.project() == before);
    CHECK (call (d, "edit.getHistory").at ("canUndo") == true); // only the fixture's commands
    CHECK (call (d, "edit.getHistory").at ("undoDescription") == "clip.importAudio");
}

TEST_CASE ("T-077 AC3 each automation command is undoable and redoable", "[automation][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;

    const auto checkUndoable = [&] (const std::string& method, const json& params)
    {
        const auto before = f.project();
        const auto renderBefore = f.render ("before", 0.5);
        call (d, method, params);
        const auto after = f.project();
        const auto renderAfter = f.render ("after", 0.5);
        CHECK (after != before);
        CHECK (maxDifference (renderBefore, renderAfter) > 0.01);

        undo (d, method);
        CHECK (f.project() == before);
        CHECK (maxDifference (f.render ("undone", 0.5), renderBefore) < 1.0e-6);

        CHECK (call (d, "edit.redo").at ("applied") == true);
        CHECK (f.project() == after);
        CHECK (maxDifference (f.render ("redone", 0.5), renderAfter) < 1.0e-6);
    };

    checkUndoable ("automation.setPoints",
                   {{"trackId", f.a}, {"target", "volume"}, {"points", {point (0, -100), point (1, 0)}}});
    checkUndoable ("automation.setPoints", {{"trackId", f.a}, {"target", "pan"}, {"points", {point (0, 1)}}});
    checkUndoable ("automation.setEnabled", {{"trackId", f.a}, {"target", "volume"}, {"enabled", false}});
    checkUndoable ("automation.setEnabled", {{"trackId", f.a}, {"target", "volume"}, {"enabled", true}});
    checkUndoable ("automation.removePoints", {{"trackId", f.a}, {"target", "pan"}});
    checkUndoable ("automation.removePoints", {{"trackId", f.a}, {"target", "volume"}, {"start", 0}, {"end", 0}});
}

TEST_CASE ("T-077 AC3 automation survives project.save and project.open", "[automation][project]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto returnId = call (d, "track.create", {{"kind", "return"}}).at ("track").at ("id").get<std::string>();
    call (d, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -6}});

    f.setPoints (f.a, "volume", json::array ({point (0, -100, 0.25), point (2, -3), point (3, 0)}));
    f.setPoints (f.a, "pan", json::array ({point (0, -0.5), point (4, 0.5)}));
    f.setPoints (f.a, "send:" + returnId, json::array ({point (0, -100), point (4, 0)}));
    f.setPoints ("master", "volume", json::array ({point (0, -12), point (4, 0)}));
    f.setPoints ("master", "pan", json::array ({point (1, 0.25)}));
    call (d, "automation.setEnabled", {{"trackId", f.a}, {"target", "pan"}, {"enabled", false}});

    const auto project = f.project();
    CHECK (project.at ("master").at ("automation").size() == 2);
    const auto renderBefore = f.render ("saved", 2.0);
    CHECK (maxDifference (f.render ("saved-again", 2.0), renderBefore) < 1.0e-6);
    const auto lanes = [&]
    {
        json result = json::array();
        for (const auto& [track, target] : std::vector<std::pair<std::string, std::string>>{
                 {f.a, "volume"}, {f.a, "pan"}, {f.a, "send:" + returnId}, {"master", "volume"}, {"master", "pan"}})
            result.push_back (f.lane (track, target));
        return result;
    };
    const auto lanesBefore = lanes();

    vibe::test::TempDir dir;
    const auto path = dir.file ("Automation.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", path}});
    call (d, "project.new");
    call (d, "project.open", {{"path", path}});

    auto reopened = f.project();
    auto expected = project;
    for (const auto* key : {"path", "name", "audioFolder", "dirty"})
    {
        reopened.erase (key);
        expected.erase (key);
    }
    CHECK (reopened == expected);
    CHECK (lanes() == lanesBefore);
    CHECK (lanesBefore[1].at ("enabled") == false);
    CHECK (maxDifference (f.render ("reopened", 2.0), renderBefore) < 1.0e-6);
}

// Review finding 1: playing master volume automation must not change the stored master volume.
TEST_CASE ("T-077 master volume automation leaves the master volume set with mixer.setVolume (render, save, open)",
           "[automation][project]")
{
    Fixture f;
    auto& d = f.dispatcher;
    call (d, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -3}});
    const auto plain = f.render ("plain", 2.0);
    const auto plainPart = f.render ("plain-part", 1.0);

    f.setPoints ("master", "volume", json::array ({point (0, -40), point (4, 0)}));
    // The render stops in the middle of the curve (beat 2, about -20 dB).
    const auto automated = f.render ("automated", 1.0);
    CHECK (maxDifference (automated, plainPart) > 0.1);
    const auto before = f.project();
    CHECK (before.at ("master").at ("volumeDb") == -3.0);

    vibe::test::TempDir dir;
    const auto path = dir.file ("MasterAutomation.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", path}});
    CHECK (f.project().at ("master").at ("volumeDb") == -3.0);
    call (d, "project.new");
    call (d, "project.open", {{"path", path}});
    CHECK (f.project().at ("master").at ("volumeDb") == -3.0);
    CHECK (maxDifference (f.render ("reopened", 1.0), automated) < 1.0e-6);
    CHECK (f.project().at ("master").at ("volumeDb") == -3.0);

    call (d, "automation.removePoints", {{"trackId", "master"}, {"target", "volume"}});
    CHECK (f.project().at ("master").at ("volumeDb") == -3.0);
    CHECK (maxDifference (f.render ("removed", 2.0), plain) < 1.0e-6);
}

// Review finding 2: renders never change the values reported for automated targets, and switched off or removed
// automation leaves each target at the value set with its own command (whatever was rendered before).
TEST_CASE ("T-077 rendering automation leaves send levels and built-in device parameters at their command values",
           "[automation][render]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto returnId = call (d, "track.create", {{"kind", "return"}}).at ("track").at ("id").get<std::string>();
    call (d, "send.add", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -1}});
    // Compressor with threshold 0 dB: the -6 dBFS sine is not compressed, makeup is a plain gain. EQ: mid band 1 at
    // the sine's frequency.
    const auto addEffect = [&] (const std::string& pluginId)
    {
        return call (d, "device.addEffect", {{"trackId", f.a}, {"pluginId", pluginId}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    };
    const auto compressor = addEffect ("compressor");
    const auto eq = addEffect ("eq");
    call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "threshold"}, {"value", 0}});
    call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "makeup"}, {"value", 6}});
    call (d, "device.setParameter", {{"deviceId", eq}, {"parameterId", "mid1Freq"}, {"value", 1000}});
    call (d, "device.setParameter", {{"deviceId", eq}, {"parameterId", "mid1Gain"}, {"value", -6}});

    const auto parameter = [&] (const std::string& device, const std::string& id)
    { return call (d, "device.getParameter", {{"deviceId", device}, {"parameterId", id}}).at ("parameter"); };
    const auto makeupBefore = parameter (compressor, "makeup");
    const auto eqGainBefore = parameter (eq, "mid1Gain");
    CHECK (makeupBefore.at ("value") == 6.0);
    CHECK (eqGainBefore.at ("value") == -6.0);

    const auto plain = f.render ("plain", 2.0);
    const auto plainPart = f.render ("plain-part", 1.0);
    const auto stateBefore = f.project();

    const std::vector<std::string> targets{"send:" + returnId, "device:" + compressor + ":makeup",
                                           "device:" + eq + ":mid1Gain"};
    f.setPoints (f.a, targets[0], json::array ({point (0, -100), point (4, 6)}));
    f.setPoints (f.a, targets[1], json::array ({point (0, 0), point (4, 1)}));
    f.setPoints (f.a, targets[2], json::array ({point (0, 1), point (4, 0)}));
    const auto withAutomation = f.project();

    // Renders (stopping in the middle of the curves) change neither project.get nor device.getParameter.
    const auto automated = f.render ("automated", 1.0);
    CHECK (maxDifference (automated, plainPart) > 0.1);
    CHECK (maxDifference (f.render ("automated-twice", 1.0), automated) < 1.0e-6);
    CHECK (f.project() == withAutomation);
    CHECK (parameter (compressor, "makeup") == makeupBefore);
    CHECK (parameter (eq, "mid1Gain") == eqGainBefore);

    // A command value set while the automation plays is reported, kept and used once the automation is off;
    // undoing it brings the previous value back.
    call (d, "send.setLevel", {{"trackId", f.a}, {"returnTrackId", returnId}, {"levelDb", -2}});
    call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "makeup"}, {"value", 3}});
    f.render ("automated-again", 1.5);
    CHECK (f.track (f.a).at ("sends")[0].at ("levelDb") == -2.0);
    CHECK (parameter (compressor, "makeup").at ("value") == 3.0);
    CHECK (call (d, "automation.get", {{"trackId", f.a}, {"target", targets[1]}}).at ("lane").at ("points").size() ==
           2);
    undo (d, "device.setParameter");
    undo (d, "send.setLevel");
    f.render ("automated-undone", 1.5);
    CHECK (f.project() == withAutomation);
    CHECK (parameter (compressor, "makeup") == makeupBefore);

    // Switched off: the render equals the render before the automation was added.
    for (const auto& target : targets)
        call (d, "automation.setEnabled", {{"trackId", f.a}, {"target", target}, {"enabled", false}});
    CHECK (maxDifference (f.render ("disabled", 2.0), plain) < 1.0e-6);
    CHECK (parameter (compressor, "makeup") == makeupBefore);
    CHECK (parameter (eq, "mid1Gain") == eqGainBefore);

    // Removed (after another partial render with the automation on): the same.
    for (const auto& target : targets)
        call (d, "automation.setEnabled", {{"trackId", f.a}, {"target", target}, {"enabled", true}});
    CHECK (maxDifference (f.render ("enabled", 1.0), automated) < 1.0e-6);
    for (const auto& target : targets)
        call (d, "automation.removePoints", {{"trackId", f.a}, {"target", target}});
    CHECK (maxDifference (f.render ("removed", 2.0), plain) < 1.0e-6);
    CHECK (f.project() == stateBefore);
    CHECK (parameter (compressor, "makeup") == makeupBefore);
    CHECK (parameter (eq, "mid1Gain") == eqGainBefore);
}

// Review finding 2: a single point, enabled or switched off, never takes over the command value.
TEST_CASE ("T-077 a single automation point is not moved by the target's own command", "[automation][render]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto compressor = call (d, "device.addEffect", {{"trackId", f.a}, {"pluginId", "compressor"}})
                                .at ("device")
                                .at ("id")
                                .get<std::string>();
    call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "threshold"}, {"value", 0}});
    const auto target = "device:" + compressor + ":makeup";
    f.setPoints (f.a, target, json::array ({point (1, 0.5)}));
    const auto held = f.render ("held", 0.5);

    call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "makeup"}, {"value", 6}});
    CHECK (f.lane (f.a, target).at ("points") == json::array ({point (1, 0.5)}));
    CHECK (maxDifference (f.render ("held-again", 0.5), held) < 1.0e-6);

    call (d, "automation.setEnabled", {{"trackId", f.a}, {"target", target}, {"enabled", false}});
    call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "makeup"}, {"value", 0}});
    CHECK (f.lane (f.a, target).at ("points") == json::array ({point (1, 0.5)}));
    call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "makeup"}, {"value", 12}});
    const auto twelve = f.render ("twelve", 0.5);
    CHECK (toDb (rmsAround (twelve, 0.25)) ==
           Catch::Approx (toDb (sineAmplitude / std::sqrt (2.0)) + 12.0).margin (0.1));
    call (d, "automation.setEnabled", {{"trackId", f.a}, {"target", target}, {"enabled", true}});
    CHECK (maxDifference (f.render ("held-third", 0.5), held) < 1.0e-6);
}

TEST_CASE ("T-077 automation keeps its beat positions when the tempo changes", "[automation][transport]")
{
    Fixture f;
    f.setPoints (f.a, "volume", json::array ({point (0, -100), point (4, 0)}));
    call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 60}});
    CHECK (f.lane (f.a, "volume").at ("points") == json::array ({point (0, -100), point (4, 0)}));

    // At 60 BPM beat 4 is at 4 s: at 2 s (beat 2) the level is -13.9 dB below the source (20 ln(2/4)).
    const auto rendered = f.render ("slow", 2.5);
    const auto measuredDb = toDb (rmsAround (rendered, 2.0));
    CHECK (measuredDb == Catch::Approx (toDb (sineAmplitude / std::sqrt (2.0)) + 20.0 * std::log (0.5)).margin (0.5));

    undo (f.dispatcher, "transport.setTempo");
    CHECK (f.lane (f.a, "volume").at ("points") == json::array ({point (0, -100), point (4, 0)}));
}

// AC2: VibeTestGain (gainDb -60..+12 dB, linear, so normalized = (dB + 60) / 72) after VibeTestSynth's C4 sine
// (amplitude 0.5) for one beat (0.5 s at 120 BPM); the gain is automated from -60 dB at beat 0 to 0 dB at beat 1.
TEST_CASE ("T-077 AC2 automating VibeTestGain.gainDb changes the render as expected (golden)",
           "[automation][golden][vst3]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher d (testEngine.engine());
    const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
    d.context().pluginScanner().workerExecutable = engineExe;
    call (d, "plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});

    call (d, "project.new");
    const auto midi = call (d, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (d, "device.addInstrument", {{"trackId", midi}, {"pluginId", catalogueId (d, "VibeTestSynth")}});
    const auto gain = call (d, "device.addEffect", {{"trackId", midi}, {"pluginId", catalogueId (d, "VibeTestGain")}})
                          .at ("device")
                          .at ("id")
                          .get<std::string>();
    const auto clip = call (d, "clip.createMidi", {{"trackId", midi}, {"start", 0}, {"length", 1}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    call (d, "notes.add",
          {{"clipId", clip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 1}, {"velocity", 127}}}}});

    // The target id comes from listTargets.
    std::string target;
    const auto targets = call (d, "automation.listTargets", {{"trackId", midi}});
    for (const auto& candidate : targets.at ("targets"))
        if (candidate.value ("deviceId", "") == gain && candidate.at ("name") == "VibeTestGain: Gain")
            target = candidate.at ("target").get<std::string>();
    REQUIRE (target == "device:" + gain + ":894136413");

    const auto render = [&] (const juce::String& name, double seconds = 0.6)
    {
        const auto file = testEngine.tempDir().file (name + ".wav");
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        options.bitDepth = 16;
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds));
        const auto result = vibe::renderToWav (*d.context().project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        pumpMessageLoop (5);
        return readWav (file);
    };

    const auto plain = render ("plain");
    const auto lane = call (d, "automation.setPoints",
                            {{"trackId", midi}, {"target", target}, {"points", {point (0, 0), point (1, 60.0 / 72.0)}}})
                          .at ("lane");
    CHECK (lane.at ("unit") == "normalized");
    CHECK (lane.at ("points")[1].at ("value") == 0.833333);
    const auto automated = render ("automated");

    // The level rises linearly in dB from -60 dB at 0 s to 0 dB at 0.5 s (VST3 parameters change once per 512-sample
    // block, 10.7 ms = 1.3 dB of this ramp, hence the tolerance).
    for (const double seconds : {0.15, 0.3, 0.45})
    {
        const auto expectedDb = toDb (rmsAround (plain, seconds)) - 60.0 + 120.0 * seconds;
        const auto measuredDb = toDb (rmsAround (automated, seconds));
        INFO (seconds << " s: measured " << measuredDb << " dB, expected " << expectedDb << " dB");
        CHECK (std::abs (measuredDb - expectedDb) <= 1.5);
    }
    // Without automation the gain is at its default (0 dB): the plain render is the synth's sine (amplitude 0.5).
    CHECK (toDb (rmsAround (plain, 0.3)) == Catch::Approx (toDb (0.5 / std::sqrt (2.0))).margin (0.5));

    juce::AudioBuffer<float> mono (1, automated.getNumSamples());
    for (int i = 0; i < automated.getNumSamples(); ++i)
        REQUIRE (juce::exactlyEqual (automated.getSample (0, i), automated.getSample (1, i)));
    mono.copyFrom (0, 0, automated, 0, 0, automated.getNumSamples());
    const auto candidate = testEngine.tempDir().file ("candidate.wav");
    REQUIRE (vibe::test::writeWav (candidate, mono, renderRate, 16));
    const auto golden = vibe::test::compareWithGolden (candidate, "automation-testgain-ramp-c4-1beat-mono-16bit.wav");
    if (golden.updated)
        WARN (golden.message);
    INFO (golden.message);
    CHECK (golden.passed);

    // Review finding 4: the renders below stop in the middle of the curve (0.25 s = beat 0.5, -30 dB, normalized
    // 0.4167), away from the parameter's value (its default, 0 dB = 0.8333). The parameter reports its own value
    // whatever was rendered, and switched off (or removed) the automation leaves the plugin at that value.
    const auto parameter = [&]
    { return call (d, "device.getParameter", {{"deviceId", gain}, {"parameterId", "894136413"}}).at ("parameter"); };
    const auto ownValue = parameter();
    CHECK (ownValue.at ("normalized") == Catch::Approx (60.0 / 72.0).margin (1.0e-6));
    render ("mid-curve", 0.25);
    CHECK (parameter() == ownValue);
    call (d, "automation.setEnabled", {{"trackId", midi}, {"target", target}, {"enabled", false}});
    CHECK (parameter() == ownValue);
    CHECK (maxDifference (render ("disabled"), plain) < 1.0e-4);
    undo (d, "automation.setEnabled");
    CHECK (maxDifference (render ("enabled"), automated) < 1.0e-4);

    // Undoing the points removes the automation.
    render ("mid-curve-again", 0.25);
    undo (d, "automation.setPoints");
    CHECK (call (d, "automation.get", {{"trackId", midi}, {"target", target}}).at ("lane").at ("points") ==
           json::array());
    CHECK (parameter() == ownValue);
    CHECK (maxDifference (render ("undone"), plain) < 1.0e-4);

    // Saved after a render that stopped mid-curve, the project keeps the parameter's own value; removed after the
    // project is opened again, the automation leaves the plugin at that value.
    CHECK (call (d, "edit.redo").at ("applied") == true);
    render ("mid-curve-saved", 0.25);
    vibe::test::TempDir dir;
    const auto path = dir.file ("Vst3Automation.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", path}});
    call (d, "project.new");
    call (d, "project.open", {{"path", path}});
    CHECK (parameter() == ownValue);
    CHECK (maxDifference (render ("reopened"), automated) < 1.0e-4);
    render ("reopened-mid-curve", 0.25);
    call (d, "automation.removePoints", {{"trackId", midi}, {"target", target}});
    CHECK (parameter() == ownValue);
    CHECK (maxDifference (render ("removed"), plain) < 1.0e-4);
}

namespace
{
/** JUCE + EngineHost on the real-time null device (as `vibe-engine --headless`), settings in a temp folder. */
class RealtimeEngine final
{
public:
    RealtimeEngine()
        : host (makeOptions (settings))
    {
    }

    [[nodiscard]] vibe::EngineHost& engineHost() noexcept { return host; }

private:
    static vibe::EngineHostOptions makeOptions (const vibe::test::TempDir& dir)
    {
        vibe::EngineHostOptions options;
        options.applicationName = "VibeDAWTests";
        options.settingsDirectory = dir.path();
        options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
        return options;
    }

    juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::EngineHost host;
};
} // namespace

// Review findings 1 and 2 in live playback: while automation plays, project.get and device.getParameter keep
// reporting the command values, and a project saved during or after playback keeps them.
TEST_CASE ("T-077 live playback of automation leaves the command values (sends, master, built-in and VST3 devices)",
           "[automation][project][realtime][vst3]")
{
    RealtimeEngine testEngine;
    REQUIRE (testEngine.engineHost().audioDeviceError().empty());
    vibe::test::TempDir dir;
    {
        CommandDispatcher d (testEngine.engineHost().engine());
        d.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        const auto scanned =
            call (d, "plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
        call (d, "project.new");
        const auto a =
            call (d, "track.create", {{"kind", "audio"}, {"name", "A"}}).at ("track").at ("id").get<std::string>();
        const auto wav = dir.file ("sine.wav");
        REQUIRE (vibe::test::writeSineWav (wav, 3.0, sineHz));
        call (d, "clip.importAudio", {{"trackId", a}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        const auto returnId = call (d, "track.create", {{"kind", "return"}}).at ("track").at ("id").get<std::string>();
        call (d, "send.add", {{"trackId", a}, {"returnTrackId", returnId}, {"levelDb", -6}});
        call (d, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -3}});
        const auto compressor = call (d, "device.addEffect", {{"trackId", a}, {"pluginId", "compressor"}})
                                    .at ("device")
                                    .at ("id")
                                    .get<std::string>();
        call (d, "device.setParameter", {{"deviceId", compressor}, {"parameterId", "makeup"}, {"value", 6}});
        std::string gainPluginId;
        for (const auto& plugin : scanned.at ("plugins"))
            if (plugin.at ("name") == "VibeTestGain")
                gainPluginId = plugin.at ("id").get<std::string>();
        REQUIRE_FALSE (gainPluginId.empty());
        const auto gain = call (d, "device.addEffect", {{"trackId", a}, {"pluginId", gainPluginId}})
                              .at ("device")
                              .at ("id")
                              .get<std::string>();
        call (d, "device.setParameter", {{"deviceId", gain}, {"parameterId", "894136413"}, {"normalized", 0.75}});

        const auto setPoints = [&] (const std::string& trackId, const std::string& target, const json& points)
        { call (d, "automation.setPoints", {{"trackId", trackId}, {"target", target}, {"points", points}}); };
        setPoints (a, "send:" + returnId, json::array ({point (0, -100), point (8, 6)}));
        setPoints ("master", "volume", json::array ({point (0, -40), point (8, 0)}));
        setPoints (a, "device:" + compressor + ":makeup", json::array ({point (0, 0), point (8, 1)}));
        setPoints (a, "device:" + gain + ":894136413", json::array ({point (0, 0), point (8, 1)}));

        const auto parameters = [&]
        {
            return json::array ({call (d, "device.getParameter", {{"deviceId", compressor}, {"parameterId", "makeup"}}),
                                 call (d, "device.getParameter", {{"deviceId", gain}, {"parameterId", "894136413"}})});
        };
        const auto state = [&]
        {
            auto result = call (d, "project.get");
            for (const auto* key : {"dirty", "path", "name", "audioFolder"}) // saving changes these
                result.erase (key);
            return result;
        };
        const auto expected = state();
        const auto expectedParameters = parameters();

        REQUIRE (call (d, "transport.play").at ("playing") == true);
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds (600);
        while (std::chrono::steady_clock::now() < end)
        {
            pumpMessageLoop (20);
            CHECK (state() == expected);
            CHECK (parameters() == expectedParameters);
        }
        const auto path = dir.file ("Live.vibe").getFullPathName().toStdString();
        call (d, "project.save", {{"path", path}}); // while playing
        call (d, "transport.stop");
        pumpMessageLoop (20);
        CHECK (state() == expected);
        CHECK (parameters() == expectedParameters);

        call (d, "project.new");
        call (d, "project.open", {{"path", path}});
        CHECK (state() == expected);
        CHECK (parameters() == expectedParameters);
    }
}
