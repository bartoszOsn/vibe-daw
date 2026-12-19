// T-017: device.addInstrument and the built-in synth.
// AC1: rendering C4 for 1 bar through the default synth matches the golden file (golden test).
// AC2: rendering an empty MIDI clip produces silence (golden test).
// Plus: the command's effect on project.get, its errors, undo, save/open and render determinism.

#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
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

std::string createTrack (CommandDispatcher& dispatcher, const std::string& kind, const std::string& name)
{
    return call (dispatcher, "track.create", {{"kind", kind}, {"name", name}})
        .at ("track")
        .at ("id")
        .get<std::string>();
}

json devicesOf (CommandDispatcher& dispatcher, std::size_t trackIndex)
{
    return call (dispatcher, "project.get").at ("tracks").at (trackIndex).at ("devices");
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string midi;
    std::string audio;

    Fixture()
    {
        call (dispatcher, "project.new");
        midi = createTrack (dispatcher, "midi", "Keys");
        audio = createTrack (dispatcher, "audio", "Vox");
        pumpMessageLoop();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }
};

/** Golden render settings: 48 kHz, block size 512, 16-bit PCM (no dither); the length is one 4/4 bar at the
    project's 120 BPM (2 s) plus 0.25 s for the synth's 150 ms release. */
constexpr double renderRate = 48000.0;
constexpr double barSeconds = 2.0;
constexpr double tailSeconds = 0.25;

/** Renders the project's master (stereo) and returns its samples. */
juce::AudioBuffer<float> renderMaster (Fixture& f, const juce::File& file)
{
    vibe::RenderOptions options;
    options.sampleRate = renderRate;
    options.blockSize = 512;
    options.bitDepth = 16;

    const tracktion::TimeRange range (tracktion::TimePosition(),
                                      tracktion::TimePosition::fromSeconds (barSeconds + tailSeconds));
    const auto render = vibe::renderToWav (f.edit(), range, file, options);
    INFO (render.error);
    REQUIRE (render.ok);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    REQUIRE (reader->numChannels == 2);
    REQUIRE (reader->lengthInSamples ==
             static_cast<juce::int64> (std::llround ((barSeconds + tailSeconds) * renderRate)));

    juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

/** The synth is centred (both channels identical), so goldens store one channel (ADR-016: keep goldens small). */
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

/** MIDI track "Keys" with the default synth and a 1-bar clip; C4 for the whole bar if `withNote`. */
void buildOneBar (Fixture& f, bool withNote)
{
    call (f.dispatcher, "device.addInstrument", {{"trackId", f.midi}});
    const auto clip = call (f.dispatcher, "clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 4}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    if (withNote)
        call (f.dispatcher, "notes.add",
              {{"clipId", clip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 4}, {"velocity", 100}}}}});
    pumpMessageLoop();
}
} // namespace

TEST_CASE ("T-017 AC1 rendering C4 for 1 bar through the default synth matches the golden file", "[golden][devices]")
{
    Fixture f;
    buildOneBar (f, true);

    const auto stereo = renderMaster (f, f.testEngine.tempDir().file ("c4-stereo.wav"));

    // Sanity checks independent of the golden: audible during the bar, silent after the release.
    const auto barEnd = static_cast<int> (barSeconds * renderRate);
    const auto releaseEnd = barEnd + static_cast<int> (0.16 * renderRate);
    const auto peak = peakOf (stereo, 0, barEnd);
    CHECK (juce::Decibels::gainToDecibels (peak) > -30.0f);
    CHECK (peak < 0.5f);
    CHECK (juce::exactlyEqual (peakOf (stereo, releaseEnd, stereo.getNumSamples()), 0.0f));

    // Pitch C4 = 261.63 Hz (period 183.5 samples at 48 kHz): the autocorrelation of the sustained part
    // (0.5 s .. 1.5 s) peaks at a lag of 183 or 184 samples within 100..250 (the period is not an integer, so
    // two periods, 367 samples, would correlate even better).
    const auto from = static_cast<int> (0.5 * renderRate);
    const auto to = static_cast<int> (1.5 * renderRate);
    int bestLag = 0;
    double bestCorrelation = 0.0;
    for (int lag = 100; lag <= 250; ++lag)
    {
        double correlation = 0.0;
        for (int i = from; i < to; ++i)
            correlation += static_cast<double> (stereo.getSample (0, i)) * stereo.getSample (0, i + lag);
        if (correlation > bestCorrelation)
        {
            bestCorrelation = correlation;
            bestLag = lag;
        }
    }
    INFO ("autocorrelation peak at lag " << bestLag);
    CHECK ((bestLag == 183 || bestLag == 184));

    const auto mono = monoGoldenCandidate (stereo, f.testEngine.tempDir().file ("c4-mono.wav"));
    checkGolden (mono, "synth-c4-1bar-mono-16bit.wav");
}

TEST_CASE ("T-017 AC2 rendering an empty MIDI clip through the synth produces silence (golden)", "[golden][devices]")
{
    Fixture f;
    buildOneBar (f, false);

    const auto stereo = renderMaster (f, f.testEngine.tempDir().file ("empty-stereo.wav"));
    CHECK (juce::exactlyEqual (peakOf (stereo, 0, stereo.getNumSamples()), 0.0f));

    const auto mono = monoGoldenCandidate (stereo, f.testEngine.tempDir().file ("empty-mono.wav"));
    checkGolden (mono, "synth-empty-clip-1bar-mono-16bit.wav");
}

TEST_CASE ("T-017 synth renders are bit-identical when repeated in one process", "[render][devices]")
{
    Fixture f;
    buildOneBar (f, true);

    // A chord and a second note on another track (voices of two plugin instances, overlapping notes).
    const auto clip = call (f.dispatcher, "project.get").at ("tracks").at (0).at ("clips").at (0).at ("id");
    call (f.dispatcher, "notes.add",
          {{"clipId", clip},
           {"notes",
            {{{"pitch", 64}, {"start", 1}, {"length", 2}, {"velocity", 80}},
             {{"pitch", 67}, {"start", 1.5}, {"length", 0.25}, {"velocity", 127}}}}});
    const auto bass = createTrack (f.dispatcher, "midi", "Bass");
    call (f.dispatcher, "device.addInstrument", {{"trackId", bass}});
    const auto bassClip =
        call (f.dispatcher, "clip.createMidi", {{"trackId", bass}, {"start", 0}, {"length", 4}}).at ("clip").at ("id");
    call (f.dispatcher, "notes.add",
          {{"clipId", bassClip}, {"notes", {{{"pitch", 36}, {"start", 0.5}, {"length", 3}, {"velocity", 90}}}}});
    pumpMessageLoop();

    const auto first = renderMaster (f, f.testEngine.tempDir().file ("first.wav"));
    const auto second = renderMaster (f, f.testEngine.tempDir().file ("second.wav"));

    REQUIRE (first.getNumSamples() == second.getNumSamples());
    int differing = 0;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < first.getNumSamples(); ++i)
            if (!juce::exactlyEqual (first.getSample (ch, i), second.getSample (ch, i)))
                ++differing;
    CHECK (differing == 0);
    CHECK (peakOf (first, 0, first.getNumSamples()) > 0.01f);
}

TEST_CASE ("T-017 device.addInstrument adds the built-in synth to project.get", "[commands][devices]")
{
    Fixture f;
    auto& d = f.dispatcher;
    CHECK (devicesOf (d, 0) == json::array());
    CHECK (devicesOf (d, 1) == json::array());

    SECTION ("defaults: kind builtin, pluginId synth")
    {
        const auto result = call (d, "device.addInstrument", {{"trackId", f.midi}});
        const auto device = result.at ("device");
        CHECK_FALSE (result.contains ("replacedDeviceId"));
        CHECK (device.at ("kind").get<std::string>() == "builtin");
        CHECK (device.at ("pluginId").get<std::string>() == "synth");
        CHECK (device.at ("name").get<std::string>() == "Synth");
        CHECK_FALSE (device.at ("id").get<std::string>().empty());
        CHECK (devicesOf (d, 0) == json::array ({device}));
        CHECK (devicesOf (d, 1) == json::array());
        CHECK (call (d, "track.list").at ("tracks").at (0).at ("devices") == json::array ({device}));
    }

    SECTION ("explicit kind and pluginId")
    {
        const auto device =
            call (d, "device.addInstrument", {{"trackId", f.midi}, {"kind", "builtin"}, {"pluginId", "synth"}})
                .at ("device");
        CHECK (devicesOf (d, 0) == json::array ({device}));
    }

    SECTION ("a second instrument replaces the first")
    {
        const auto first = call (d, "device.addInstrument", {{"trackId", f.midi}}).at ("device");
        pumpMessageLoop();
        const auto result = call (d, "device.addInstrument", {{"trackId", f.midi}});
        CHECK (result.at ("replacedDeviceId") == first.at ("id"));
        CHECK (result.at ("device").at ("id") != first.at ("id"));
        CHECK (devicesOf (d, 0) == json::array ({result.at ("device")}));
    }

    SECTION ("the device is listed after save and open with the same id")
    {
        const auto device = call (d, "device.addInstrument", {{"trackId", f.midi}}).at ("device");
        pumpMessageLoop();
        const auto before = call (d, "project.get");

        vibe::test::TempDir dir;
        const auto path = dir.file ("synth.vibe").getFullPathName().toStdString();
        call (d, "project.save", {{"path", path}});
        call (d, "project.new");
        call (d, "project.open", {{"path", path}});
        CHECK (devicesOf (d, 0) == json::array ({device}));
        CHECK (call (d, "project.get").at ("tracks") == before.at ("tracks"));
    }
}

TEST_CASE ("T-017 device.addInstrument rejects invalid targets and ids", "[commands][devices]")
{
    Fixture f;
    auto& d = f.dispatcher;
    pumpMessageLoop();
    const auto before = call (d, "project.get");

    callExpectingError (d, "device.addInstrument", {{"trackId", "nope"}}, ErrorCode::trackNotFound);

    auto audio = callExpectingError (d, "device.addInstrument", {{"trackId", f.audio}}, ErrorCode::invalidParams);
    CHECK (audio.error().data.at ("path").get<std::string>() == "params.trackId");

    auto unknown = callExpectingError (d, "device.addInstrument", {{"trackId", f.midi}, {"pluginId", "theremin"}},
                                       ErrorCode::invalidParams);
    CHECK (unknown.error().data.at ("path").get<std::string>() == "params.pluginId");
    CHECK (unknown.error().message.find ("\"synth\"") != std::string::npos);

    auto kind = callExpectingError (d, "device.addInstrument", {{"trackId", f.midi}, {"kind", "vst3"}},
                                    ErrorCode::invalidParams);
    CHECK (kind.error().data.at ("path").get<std::string>() == "params.kind");

    callExpectingError (d, "device.addInstrument", json::object(), ErrorCode::invalidParams);

    CHECK (call (d, "project.get") == before);
    CHECK (call (d, "edit.undo") == json ({{"applied", true}, {"description", "track.create"}}));
}

TEST_CASE ("T-017 device.addInstrument is one undo step, also when replacing", "[commands][devices][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;

    const auto empty = call (d, "project.get");
    const auto first = call (d, "device.addInstrument", {{"trackId", f.midi}}).at ("device");
    pumpMessageLoop();
    const auto withFirst = call (d, "project.get");
    const auto second = call (d, "device.addInstrument", {{"trackId", f.midi}}).at ("device");
    pumpMessageLoop();
    const auto withSecond = call (d, "project.get");

    CHECK (call (d, "edit.undo") == json ({{"applied", true}, {"description", "device.addInstrument"}}));
    pumpMessageLoop();
    CHECK (call (d, "project.get") == withFirst);
    CHECK (call (d, "edit.undo") == json ({{"applied", true}, {"description", "device.addInstrument"}}));
    pumpMessageLoop();
    CHECK (call (d, "project.get") == empty);

    call (d, "edit.redo");
    call (d, "edit.redo");
    pumpMessageLoop();
    CHECK (call (d, "project.get") == withSecond);
    CHECK (devicesOf (d, 0).at (0).at ("id") == second.at ("id"));
}
