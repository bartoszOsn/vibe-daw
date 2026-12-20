// T-022: audio clip properties and edits.
// AC1: clip gain -6 dB lowers the rendered peak by 6.0 +- 0.1 dB.
// AC2: a 1-beat fade-in renders a ramp: the first sample is 0 and the first quarter of the fade is quieter than the
//      last quarter (golden).
// AC3: offset and split on an audio clip render the expected part of the source (golden).
// AC4: each new command is undoable (here, and in the T-005 AC3 undo-case table in CommandDispatcherTests.cpp).
// Also: clip.move/resize/duplicate/update on audio clips, notes.* on audio clips, direct (proxy-free) playback of
// opened projects, and live playback reading the save-as folder.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/Clips.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double renderRate = 48000.0;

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

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

double number (const json& value)
{
    return value.get<double>();
}

/** 0.25 s at 48 kHz, mono: a 440 Hz sine whose amplitude grows linearly from 0.2 to 0.8, so every part of the file
    is distinguishable (an offset or split that plays the wrong part fails the sample comparison). */
juce::AudioBuffer<float> rampedSine (double seconds = 0.25)
{
    const auto length = static_cast<int> (std::llround (seconds * renderRate));
    juce::AudioBuffer<float> buffer (1, length);
    for (int i = 0; i < length; ++i)
    {
        const auto amplitude = 0.2 + 0.6 * static_cast<double> (i) / length;
        buffer.setSample (0, i,
                          static_cast<float> (amplitude * std::sin (juce::MathConstants<double>::twoPi * 440.0 *
                                                                    static_cast<double> (i) / renderRate)));
    }
    return buffer;
}

/** A 440 Hz cosine at 0.5: its first sample is 0.5, so a silent first rendered sample proves the fade. */
juce::AudioBuffer<float> cosine (double seconds)
{
    const auto length = static_cast<int> (std::llround (seconds * renderRate));
    juce::AudioBuffer<float> buffer (1, length);
    for (int i = 0; i < length; ++i)
        buffer.setSample (0, i,
                          0.5f * static_cast<float> (std::cos (juce::MathConstants<double>::twoPi * 440.0 *
                                                               static_cast<double> (i) / renderRate)));
    return buffer;
}

juce::AudioBuffer<float> readFile (const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                     static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string audio;
    std::string audio2;
    std::string midi;

    Fixture()
    {
        call (dispatcher, "project.new");
        audio = createTrack ("audio");
        audio2 = createTrack ("audio");
        midi = createTrack ("midi");
        pumpMessageLoop();
    }

    std::string createTrack (const std::string& kind)
    {
        return call (dispatcher, "track.create", {{"kind", kind}}).at ("track").at ("id").get<std::string>();
    }

    vibe::model::Project& project() { return *dispatcher.context().project(); }

    /** Writes `buffer` as a 16-bit mono WAV named `name` and returns the file. */
    juce::File writeSource (const juce::String& name, const juce::AudioBuffer<float>& buffer)
    {
        const auto file = testEngine.tempDir().file (name);
        REQUIRE (vibe::test::writeWav (file, buffer, renderRate, 16));
        return file;
    }

    json import (const juce::File& file, double start, const std::string& trackId = {})
    {
        const auto clip =
            call (dispatcher, "clip.importAudio",
                  {{"trackId", trackId.empty() ? audio : trackId}, {"filePath", pathOf (file)}, {"start", start}})
                .at ("clip");
        pumpMessageLoop();
        return clip;
    }

    json run (std::string_view method, const json& params)
    {
        auto result = call (dispatcher, method, params);
        pumpMessageLoop();
        return result;
    }

    json projectJson() { return call (dispatcher, "project.get"); }

    int undoSteps() { return project().undoManager().getUndoDescriptions().size(); }

    /** Offline render of [from, to) seconds (48 kHz, block 512) as 32-bit float stereo; returns the left channel
        after checking that both channels are identical (mono source, centre pan). */
    juce::AudioBuffer<float> render (double from, double to, const juce::String& name)
    {
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const auto file = testEngine.tempDir().file (name + "-stereo.wav");
        const auto result = vibe::renderToWav (
            project(), {tracktion::TimePosition::fromSeconds (from), tracktion::TimePosition::fromSeconds (to)}, file,
            options);
        INFO (result.error);
        REQUIRE (result.ok);

        const auto stereo = readFile (file);
        REQUIRE (stereo.getNumChannels() == 2);
        juce::AudioBuffer<float> left (1, stereo.getNumSamples());
        for (int i = 0; i < stereo.getNumSamples(); ++i)
        {
            REQUIRE (juce::exactlyEqual (stereo.getSample (0, i), stereo.getSample (1, i)));
            left.setSample (0, i, stereo.getSample (0, i));
        }
        return left;
    }

    /** Writes `mono` as 16-bit and compares it with the golden `goldenName` (ADR-016). */
    void checkGolden (const juce::AudioBuffer<float>& mono, const std::string& goldenName)
    {
        const auto file = testEngine.tempDir().file (juce::String (goldenName));
        REQUIRE (vibe::test::writeWav (file, mono, renderRate, 16));
        const auto result = vibe::test::compareWithGolden (file, goldenName);
        if (result.updated)
            WARN (result.message);
        INFO (result.message);
        CHECK (result.passed);
    }
};

/** Level of a centre-panned mono clip on a track at 0 dB through a new project's master at 0 dB: unity (the track
    pan law is unity at the centre, ADR-057). Before T-049 it was -3 dB because of Tracktion's default master volume
    for new Edits, not because of a pan law. */
const float centreGain = 1.0f;

/** Largest |rendered[at + i] - centreGain * source[from + i]| for i in [0, count). */
float maxDiffFromSource (const juce::AudioBuffer<float>& rendered, int at, const juce::AudioBuffer<float>& source,
                         int from, int count)
{
    REQUIRE (at + count <= rendered.getNumSamples());
    REQUIRE (from + count <= source.getNumSamples());
    float maxDiff = 0.0f;
    for (int i = 0; i < count; ++i)
        maxDiff =
            std::max (maxDiff, std::abs (rendered.getSample (0, at + i) - centreGain * source.getSample (0, from + i)));
    return maxDiff;
}

float peakOf (const juce::AudioBuffer<float>& buffer, int start, int count)
{
    return buffer.getMagnitude (0, start, count);
}

double rmsOf (const juce::AudioBuffer<float>& buffer, int start, int count)
{
    return buffer.getRMSLevel (0, start, count);
}

/** One sample-exact tolerance for 16-bit sources rendered as float (a few LSB). */
constexpr float sampleTolerance = 2.0e-4f;
} // namespace

TEST_CASE ("T-022 AC1 clip gain -6 dB lowers the rendered peak by 6.0 +- 0.1 dB", "[audio-clip]")
{
    Fixture f;
    const auto clip = f.import (f.writeSource ("sine.wav", vibe::test::sineBuffer (0.5, 440.0, renderRate, 1)), 0);
    const auto clipId = clip.at ("id");
    CHECK (juce::exactlyEqual (number (clip.at ("gainDb")), 0.0));

    const auto atUnity = f.render (0.0, 0.5, "unity");
    const auto unityPeak = peakOf (atUnity, 0, atUnity.getNumSamples());
    REQUIRE (unityPeak > 0.3f);

    const auto changed = f.run ("clip.setGain", {{"clipId", clipId}, {"gainDb", -6}}).at ("clip");
    CHECK (juce::exactlyEqual (number (changed.at ("gainDb")), -6.0));
    CHECK (f.projectJson().at ("tracks").at (0).at ("clips").at (0) == changed);

    const auto lowered = f.render (0.0, 0.5, "lowered");
    const auto loweredPeak = peakOf (lowered, 0, lowered.getNumSamples());
    const auto dropDb = juce::Decibels::gainToDecibels (unityPeak) - juce::Decibels::gainToDecibels (loweredPeak);
    INFO ("peak " << unityPeak << " -> " << loweredPeak << " = -" << dropDb << " dB");
    CHECK (std::abs (dropDb - 6.0f) <= 0.1f);

    // Decimal values read back exactly; the range is -70..24 dB.
    CHECK (juce::exactlyEqual (
        number (f.run ("clip.setGain", {{"clipId", clipId}, {"gainDb", 0.1}}).at ("clip").at ("gainDb")), 0.1));
    for (const double bad : {-70.5, 24.5})
    {
        const auto result = callExpectingError (f.dispatcher, "clip.setGain", {{"clipId", clipId}, {"gainDb", bad}},
                                                ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.gainDb");
    }
    CHECK (juce::exactlyEqual (
        number (f.run ("clip.setGain", {{"clipId", clipId}, {"gainDb", -70}}).at ("clip").at ("gainDb")), -70.0));
    CHECK (juce::exactlyEqual (
        number (f.run ("clip.setGain", {{"clipId", clipId}, {"gainDb", 24}}).at ("clip").at ("gainDb")), 24.0));
}

TEST_CASE ("T-022 AC2 a 1-beat fade-in renders a ramp from silence (golden)", "[golden][audio-clip]")
{
    Fixture f;
    // 0.75 s cosine at beat 0 (120 BPM: 1 beat = 0.5 s = 24000 samples).
    const auto source = cosine (0.75);
    const auto clip = f.import (f.writeSource ("cosine.wav", source), 0);
    const auto changed = f.run ("clip.setFades", {{"clipId", clip.at ("id")}, {"fadeIn", 1}}).at ("clip");
    CHECK (juce::exactlyEqual (number (changed.at ("fadeIn")), 1.0));
    CHECK (juce::exactlyEqual (number (changed.at ("fadeOut")), 0.0));

    // 0 .. 0.8 s: the whole clip plus 0.05 s of silence.
    const auto rendered = f.render (0.0, 0.8, "fade-in");
    constexpr int fadeLength = 24000;
    constexpr int quarter = fadeLength / 4;

    CHECK (juce::exactlyEqual (rendered.getSample (0, 0), 0.0f)); // the source starts at 0.5
    const auto firstQuarter = rmsOf (rendered, 0, quarter);
    const auto lastQuarter = rmsOf (rendered, fadeLength - quarter, quarter);
    INFO ("RMS first quarter " << firstQuarter << ", last quarter " << lastQuarter);
    CHECK (firstQuarter < lastQuarter);

    // The ramp rises monotonically (RMS per 1/8 of the fade) and reaches full level after the fade.
    double previous = 0.0;
    for (int part = 0; part < 8; ++part)
    {
        const auto rms = rmsOf (rendered, part * fadeLength / 8, fadeLength / 8);
        CHECK (rms > previous);
        previous = rms;
    }
    CHECK (maxDiffFromSource (rendered, fadeLength, source, fadeLength, 12000) < sampleTolerance);
    CHECK (peakOf (rendered, 36000, rendered.getNumSamples() - 36000) < 1.0e-6f);

    f.checkGolden (rendered, "audio-clip-fade-in-1beat-mono-16bit.wav");
}

TEST_CASE ("T-022 AC2 fade-out and fade validation", "[audio-clip]")
{
    Fixture f;
    const auto source = cosine (0.75);
    const auto clip = f.import (f.writeSource ("cosine.wav", source), 0); // 1.5 beats
    const auto clipId = clip.at ("id");

    const auto changed = f.run ("clip.setFades", {{"clipId", clipId}, {"fadeOut", 0.5}}).at ("clip");
    CHECK (juce::exactlyEqual (number (changed.at ("fadeIn")), 0.0));
    CHECK (juce::exactlyEqual (number (changed.at ("fadeOut")), 0.5));
    const auto rendered = f.render (0.0, 0.75, "fade-out");
    CHECK (maxDiffFromSource (rendered, 0, source, 0, 24000) < sampleTolerance); // no fade-in
    CHECK (rmsOf (rendered, 24000 + 9000, 3000) < rmsOf (rendered, 24000, 3000));
    CHECK (std::abs (rendered.getSample (0, 35999)) < 1.0e-3f); // last sample of the clip is ~silent

    // In + out may not be longer than the clip; nothing changes then.
    const auto before = f.projectJson();
    auto result = callExpectingError (f.dispatcher, "clip.setFades", {{"clipId", clipId}, {"fadeIn", 1.25}},
                                      ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path") == "params.fadeIn");
    result = callExpectingError (f.dispatcher, "clip.setFades",
                                 {{"clipId", clipId}, {"fadeIn", 0.5}, {"fadeOut", 1.25}}, ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path") == "params.fadeOut");
    callExpectingError (f.dispatcher, "clip.setFades", {{"clipId", clipId}, {"fadeIn", -1}}, ErrorCode::invalidParams);
    CHECK (f.projectJson() == before);

    // Exactly the clip length is fine; both fades can be set at once.
    const auto both = f.run ("clip.setFades", {{"clipId", clipId}, {"fadeIn", 1}, {"fadeOut", 0.5}}).at ("clip");
    CHECK (juce::exactlyEqual (number (both.at ("fadeIn")), 1.0));
    CHECK (juce::exactlyEqual (number (both.at ("fadeOut")), 0.5));

    // A shorter clip shrinks both fades proportionally (as reported and played).
    const auto resized = f.run ("clip.resize", {{"clipId", clipId}, {"length", 0.75}}).at ("clip");
    CHECK (juce::exactlyEqual (number (resized.at ("fadeIn")), 0.5));
    CHECK (juce::exactlyEqual (number (resized.at ("fadeOut")), 0.25));
}

TEST_CASE ("T-022 AC3 offset and split on an audio clip render the expected part of the source (golden)",
           "[golden][audio-clip]")
{
    Fixture f;
    // 0.25 s (12000 samples) = 0.5 beat at 120 BPM.
    const auto source = rampedSine();
    const auto file = f.writeSource ("ramp.wav", source);

    // Clip A at beat 0 with offset 0.125 beat (3000 samples): it shrinks to the rest of the file.
    const auto a = f.import (file, 0);
    CHECK (juce::exactlyEqual (number (a.at ("offset")), 0.0));
    const auto offsetA = f.run ("clip.setOffset", {{"clipId", a.at ("id")}, {"offset", 0.125}}).at ("clip");
    CHECK (juce::exactlyEqual (number (offsetA.at ("offset")), 0.125));
    CHECK (juce::exactlyEqual (number (offsetA.at ("start")), 0.0));
    CHECK (juce::exactlyEqual (number (offsetA.at ("length")), 0.375));

    // Clip B at beat 0.5, split at beat 0.75, the second part moved to beat 1.
    const auto b = f.import (file, 0.5);
    const auto split = f.run ("clip.split", {{"clipId", b.at ("id")}, {"beat", 0.75}});
    const auto& first = split.at ("first");
    const auto& second = split.at ("second");
    CHECK (first.at ("id") == b.at ("id"));
    CHECK (juce::exactlyEqual (number (first.at ("length")), 0.25));
    CHECK (juce::exactlyEqual (number (first.at ("offset")), 0.0));
    CHECK (juce::exactlyEqual (number (second.at ("start")), 0.75));
    CHECK (juce::exactlyEqual (number (second.at ("length")), 0.25));
    CHECK (juce::exactlyEqual (number (second.at ("offset")), 0.25));
    CHECK (second.at ("audioFile") == b.at ("audioFile"));
    CHECK (second.at ("kind") == "audio");
    f.run ("clip.move", {{"clipId", second.at ("id")}, {"start", 1}});

    // 0 .. 0.65 s. A: samples 0..9000 = source 3000..12000; B1: 12000..18000 = source 0..6000;
    // B2: 24000..30000 = source 6000..12000; silence elsewhere.
    const auto rendered = f.render (0.0, 0.65, "offset-split");
    CHECK (maxDiffFromSource (rendered, 0, source, 3000, 9000) < sampleTolerance);
    CHECK (peakOf (rendered, 9000, 3000) < 1.0e-6f);
    CHECK (maxDiffFromSource (rendered, 12000, source, 0, 6000) < sampleTolerance);
    CHECK (peakOf (rendered, 18000, 6000) < 1.0e-6f);
    CHECK (maxDiffFromSource (rendered, 24000, source, 6000, 6000) < sampleTolerance);
    CHECK (peakOf (rendered, 30000, rendered.getNumSamples() - 30000) < 1.0e-6f);

    f.checkGolden (rendered, "audio-clip-offset-split-mono-16bit.wav");
}

TEST_CASE ("T-022 AC3 offset validation and split of fades and gain", "[audio-clip]")
{
    Fixture f;
    const auto clip = f.import (f.writeSource ("ramp.wav", rampedSine()), 0); // 0.5 beat
    const auto clipId = clip.at ("id");
    const auto before = f.projectJson();

    // The offset must lie before the end of the file.
    for (const double bad : {0.5, 0.75})
    {
        const auto result = callExpectingError (f.dispatcher, "clip.setOffset", {{"clipId", clipId}, {"offset", bad}},
                                                ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.offset");
    }
    CHECK (f.projectJson() == before);

    // Making an audio clip longer than the rest of its file is refused; shorter is fine.
    auto result = callExpectingError (f.dispatcher, "clip.resize", {{"clipId", clipId}, {"length", 0.75}},
                                      ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path") == "params.length");
    f.run ("clip.resize", {{"clipId", clipId}, {"length", 0.25}});
    const auto shifted = f.run ("clip.setOffset", {{"clipId", clipId}, {"offset", 0.25}}).at ("clip");
    CHECK (juce::exactlyEqual (number (shifted.at ("length")), 0.25)); // still fits: length kept
    callExpectingError (f.dispatcher, "clip.resize", {{"clipId", clipId}, {"length", 0.3}}, ErrorCode::invalidParams);
    f.run ("clip.setOffset", {{"clipId", clipId}, {"offset", 0}});
    f.run ("clip.resize", {{"clipId", clipId}, {"length", 0.5}});

    // Split: gain on both parts, fade-in stays on the first part, fade-out moves to the second.
    f.run ("clip.setGain", {{"clipId", clipId}, {"gainDb", -3}});
    f.run ("clip.setFades", {{"clipId", clipId}, {"fadeIn", 0.125}, {"fadeOut", 0.125}});
    const auto split = f.run ("clip.split", {{"clipId", clipId}, {"beat", 0.25}});
    for (const auto* part : {&split.at ("first"), &split.at ("second")})
        CHECK (juce::exactlyEqual (number (part->at ("gainDb")), -3.0));
    CHECK (juce::exactlyEqual (number (split.at ("first").at ("fadeIn")), 0.125));
    CHECK (juce::exactlyEqual (number (split.at ("first").at ("fadeOut")), 0.0));
    CHECK (juce::exactlyEqual (number (split.at ("second").at ("fadeIn")), 0.0));
    CHECK (juce::exactlyEqual (number (split.at ("second").at ("fadeOut")), 0.125));
    CHECK (split.at ("second").at ("color") == split.at ("first").at ("color"));
    CHECK (split.at ("second").at ("name") == split.at ("first").at ("name"));
}

TEST_CASE ("T-022 AC4 clip.setGain, clip.setFades and clip.setOffset are undoable; no-ops add no undo step",
           "[audio-clip][undo]")
{
    Fixture f;
    const auto clip = f.import (f.writeSource ("ramp.wav", rampedSine()), 0);
    const auto clipId = clip.at ("id");

    const std::vector<std::pair<std::string, json>> changes{
        {"clip.setGain", {{"clipId", clipId}, {"gainDb", -6}}},
        {"clip.setFades", {{"clipId", clipId}, {"fadeIn", 0.125}, {"fadeOut", 0.25}}},
        {"clip.setOffset", {{"clipId", clipId}, {"offset", 0.125}}},
    };
    for (const auto& [method, params] : changes)
    {
        INFO (method);
        const auto before = f.projectJson();
        const auto steps = f.undoSteps();
        f.run (method, params);
        const auto after = f.projectJson();
        CHECK (after != before);
        CHECK (f.undoSteps() == steps + 1);

        // Repeating the same values changes nothing and adds no undo step.
        f.run (method, params);
        CHECK (f.projectJson() == after);
        CHECK (f.undoSteps() == steps + 1);

        CHECK (f.run ("edit.undo", json::object()).at ("description") == method);
        CHECK (f.projectJson() == before);
        CHECK (f.run ("edit.redo", json::object()).at ("description") == method);
        CHECK (f.projectJson() == after);
    }

    // Omitted fades stay unchanged and add no undo step.
    const auto steps = f.undoSteps();
    f.run ("clip.setFades", {{"clipId", clipId}});
    CHECK (f.undoSteps() == steps);
}

TEST_CASE ("T-022 audio-only commands reject MIDI clips, MIDI-only commands reject audio clips", "[audio-clip]")
{
    Fixture f;
    const auto audioClip = f.import (f.writeSource ("ramp.wav", rampedSine()), 0).at ("id");
    const auto midiClip =
        f.run ("clip.createMidi", {{"trackId", f.midi}, {"start", 0}, {"length", 4}}).at ("clip").at ("id");
    const auto before = f.projectJson();

    const std::vector<std::pair<std::string, json>> audioOnly{
        {"clip.setGain", {{"clipId", midiClip}, {"gainDb", -6}}},
        {"clip.setFades", {{"clipId", midiClip}, {"fadeIn", 1}}},
        {"clip.setOffset", {{"clipId", midiClip}, {"offset", 1}}},
    };
    const std::vector<std::pair<std::string, json>> midiOnly{
        {"notes.add", {{"clipId", audioClip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 1}}}}}},
        {"notes.list", {{"clipId", audioClip}}},
        {"notes.remove", {{"clipId", audioClip}, {"noteIds", {"n1"}}}},
        {"notes.update", {{"clipId", audioClip}, {"notes", {{{"id", "n1"}, {"pitch", 61}}}}}},
        {"notes.quantize", {{"clipId", audioClip}, {"grid", 0.25}}},
        {"notes.transpose", {{"clipId", audioClip}, {"semitones", 1}}},
    };
    for (const auto* list : {&audioOnly, &midiOnly})
        for (const auto& [method, params] : *list)
        {
            const auto result = callExpectingError (f.dispatcher, method, params, ErrorCode::invalidParams);
            CHECK (result.error().data.at ("path") == "params.clipId");
        }

    for (const auto* method : {"clip.setGain", "clip.setOffset"})
        callExpectingError (
            f.dispatcher, method,
            {{"clipId", "no-such-clip"}, {std::string (method) == "clip.setGain" ? "gainDb" : "offset", 0}},
            ErrorCode::clipNotFound);
    callExpectingError (f.dispatcher, "clip.setFades", {{"clipId", "no-such-clip"}}, ErrorCode::clipNotFound);
    CHECK (f.projectJson() == before);
}

TEST_CASE ("T-022 clip.move, clip.resize, clip.duplicate and clip.update work on audio clips", "[audio-clip]")
{
    Fixture f;
    const auto source = rampedSine();
    const auto clip = f.import (f.writeSource ("ramp.wav", source), 0);
    const auto clipId = clip.at ("id");
    f.run ("clip.setGain", {{"clipId", clipId}, {"gainDb", -6}});
    f.run ("clip.setOffset", {{"clipId", clipId}, {"offset", 0.125}});
    f.run ("clip.setFades", {{"clipId", clipId}, {"fadeOut", 0.125}});

    // Move along the track and onto another audio track; not onto a MIDI track.
    auto moved = f.run ("clip.move", {{"clipId", clipId}, {"start", 2}}).at ("clip");
    CHECK (juce::exactlyEqual (number (moved.at ("start")), 2.0));
    moved = f.run ("clip.move", {{"clipId", clipId}, {"trackId", f.audio2}}).at ("clip");
    CHECK (moved.at ("trackId") == f.audio2);
    CHECK (juce::exactlyEqual (number (moved.at ("offset")), 0.125));
    auto result = callExpectingError (f.dispatcher, "clip.move", {{"clipId", clipId}, {"trackId", f.midi}},
                                      ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path") == "params.trackId");

    // Update name, color and mute.
    const auto updated =
        f.run ("clip.update", {{"clipId", clipId}, {"name", "Take"}, {"color", "#123456"}, {"muted", true}})
            .at ("clip");
    CHECK (updated.at ("name") == "Take");
    CHECK (updated.at ("color") == "#123456");
    CHECK (updated.at ("muted") == true);
    f.run ("clip.update", {{"clipId", clipId}, {"muted", false}});

    // Duplicate: same file, offset, gain, fades; only onto audio tracks.
    const auto copy = f.run ("clip.duplicate", {{"clipId", clipId}}).at ("clip");
    const auto original = f.run ("project.get", json::object()).at ("tracks").at (1).at ("clips").at (0);
    CHECK (copy.at ("id") != clipId);
    CHECK (juce::exactlyEqual (number (copy.at ("start")),
                               number (original.at ("start")) + number (original.at ("length"))));
    for (const auto* key : {"length", "audioFile", "gainDb", "fadeIn", "fadeOut", "offset", "name", "color", "kind"})
    {
        INFO (key);
        CHECK (copy.at (key) == original.at (key));
    }
    result = callExpectingError (f.dispatcher, "clip.duplicate", {{"clipId", clipId}, {"trackId", f.midi}},
                                 ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path") == "params.trackId");

    // The copy plays: the source from 3000 samples on at -6 dB (track and master at 0 dB), fading out over its last
    // 0.125 beat. Copy starts at beat 2.375 = 1.1875 s.
    const auto rendered = f.render (1.1875, 1.1875 + 0.1875, "duplicate");
    const auto gain = juce::Decibels::decibelsToGain (-6.0f);
    float maxDiff = 0.0f;
    for (int i = 0; i < 6000; ++i) // before the fade-out
        maxDiff = std::max (maxDiff,
                            std::abs (rendered.getSample (0, i) - gain * centreGain * source.getSample (0, 3000 + i)));
    CHECK (maxDiff < sampleTolerance);
}

TEST_CASE ("T-022 an opened project saved without the direct-playback flag still renders sample-exact",
           "[audio-clip][project]")
{
    Fixture f;
    const auto source = rampedSine();
    f.import (f.writeSource ("ramp.wav", source), 0);
    const auto folder = f.testEngine.tempDir().file ("old.vibe");
    call (f.dispatcher, "project.save", {{"path", pathOf (folder)}});

    // As written by T-021 (and other Tracktion hosts): the clip has no proxyAllowed="0".
    const auto editFile = folder.getChildFile ("project.tracktionedit");
    const auto text = editFile.loadFileAsString();
    REQUIRE (text.contains ("proxyAllowed=\"0\""));
    REQUIRE (editFile.replaceWithText (text.replace ("proxyAllowed=\"0\"", "")));

    call (f.dispatcher, "project.new");
    call (f.dispatcher, "project.open", {{"path", pathOf (folder)}});
    pumpMessageLoop();
    CHECK (f.undoSteps() == 0);

    const auto rendered = f.render (0.0, 0.3, "reopened");
    CHECK (maxDiffFromSource (rendered, 0, source, 0, 12000) < sampleTolerance);
}

TEST_CASE ("T-022 after save as, live playback reads the audio files in the new folder",
           "[audio-clip][project][realtime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::test::TempDir scratch;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
    vibe::EngineHost host (options);
    REQUIRE (host.audioDeviceError().empty());

    CommandDispatcher dispatcher (host.engine());
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    const auto wav = scratch.file ("take.wav");
    REQUIRE (vibe::test::writeSineWav (wav, 4.0));
    const auto first = scratch.file ("first.vibe");
    const auto second = scratch.file ("second.vibe");
    call (dispatcher, "project.save", {{"path", pathOf (first)}});
    const auto audioFile =
        call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (wav)}, {"start", 0}})
            .at ("clip")
            .at ("audioFile")
            .get<std::string>();
    call (dispatcher, "transport.play");

    auto& engine = host.engine();
    const auto readerFor = [&engine] (const juce::File& root, const std::string& relative)
    {
        const tracktion::AudioFile file (engine, root.getChildFile (juce::String (relative)));
        return engine.getAudioFileManager().cache.hasMappedReader (file, 0);
    };
    const auto waitFor = [] (const std::function<bool()>& condition)
    {
        for (int i = 0; i < 100 && !condition(); ++i)
            pumpMessageLoop (50);
        return condition();
    };

    // Playing from the first folder.
    REQUIRE (waitFor ([&] { return readerFor (first, audioFile); }));
    CHECK_FALSE (readerFor (second, audioFile));

    // After save as, the playback graph is rebuilt and reads the copy in the second folder.
    call (dispatcher, "project.save", {{"path", pathOf (second)}});
    CHECK (waitFor ([&] { return readerFor (second, audioFile); }));
    call (dispatcher, "transport.stop");
}

TEST_CASE ("T-028 clip.setStart on an audio clip keeps the audio at its song position", "[audio-clip][set-start]")
{
    Fixture f;
    const auto source = rampedSine(); // 0.25 s = 0.5 beat at 120 BPM
    const auto clip = f.import (f.writeSource ("ramp.wav", source), 1);
    const auto clipId = clip.at ("id");

    // Trim: the left edge moves right by 0.25 beat (6000 samples); the end and the audio stay where they are.
    const auto trimmed = f.run ("clip.setStart", {{"clipId", clipId}, {"start", 1.25}});
    CHECK (trimmed.at ("removedNoteIds").empty());
    CHECK (juce::exactlyEqual (number (trimmed.at ("clip").at ("start")), 1.25));
    CHECK (juce::exactlyEqual (number (trimmed.at ("clip").at ("length")), 0.25));
    CHECK (juce::exactlyEqual (number (trimmed.at ("clip").at ("offset")), 0.25));
    // Beat 1 = sample 24000: silence until the new start, then source 6000..12000.
    auto rendered = f.render (0.0, 1.0, "set-start-trim");
    CHECK (peakOf (rendered, 0, 30000) < 1.0e-6f);
    CHECK (maxDiffFromSource (rendered, 30000, source, 6000, 6000) < sampleTolerance);
    CHECK (peakOf (rendered, 36000, rendered.getNumSamples() - 36000) < 1.0e-6f);

    // Extend: back by 0.125 beat (3000 samples), revealing source 3000..6000 at its old song position.
    const auto beforeExtend = f.projectJson();
    const auto extended = f.run ("clip.setStart", {{"clipId", clipId}, {"start", 1.125}}).at ("clip");
    CHECK (juce::exactlyEqual (number (extended.at ("start")), 1.125));
    CHECK (juce::exactlyEqual (number (extended.at ("length")), 0.375));
    CHECK (juce::exactlyEqual (number (extended.at ("offset")), 0.125));
    rendered = f.render (0.0, 1.0, "set-start-extend");
    CHECK (peakOf (rendered, 0, 27000) < 1.0e-6f);
    CHECK (maxDiffFromSource (rendered, 27000, source, 3000, 9000) < sampleTolerance);

    // One undo step.
    f.run ("edit.undo", json::object());
    CHECK (f.projectJson() == beforeExtend);
    f.run ("edit.redo", json::object());

    // The clip cannot start before the beginning of its file (beat 1 here).
    const auto before = f.projectJson();
    const auto steps = f.undoSteps();
    const auto result = callExpectingError (f.dispatcher, "clip.setStart", {{"clipId", clipId}, {"start", 0.9}},
                                            ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path") == "params.start");
    CHECK (f.projectJson() == before);
    CHECK (f.undoSteps() == steps);

    // Extending exactly to the file start works (offset 0).
    const auto full = f.run ("clip.setStart", {{"clipId", clipId}, {"start", 1}}).at ("clip");
    CHECK (juce::exactlyEqual (number (full.at ("offset")), 0.0));
    CHECK (juce::exactlyEqual (number (full.at ("length")), 0.5));
}

TEST_CASE ("T-028 clip.setStart handles audio fades like clip.resize", "[audio-clip][set-start]")
{
    Fixture f;
    const auto file = f.writeSource ("ramp.wav", rampedSine());
    const auto a = f.import (file, 0).at ("id");
    const auto b = f.import (file, 0, f.audio2).at ("id");
    for (const auto& id : {a, b})
        f.run ("clip.setFades", {{"clipId", id}, {"fadeIn", 0.125}, {"fadeOut", 0.125}});

    // Both clips become 0.125 beat long: a by its left edge, b by its right edge. The fades (0.25 beat in total) no
    // longer fit and shrink proportionally in both cases.
    const auto trimmed = f.run ("clip.setStart", {{"clipId", a}, {"start", 0.375}}).at ("clip");
    const auto resized = f.run ("clip.resize", {{"clipId", b}, {"length", 0.125}}).at ("clip");
    CHECK (juce::exactlyEqual (number (trimmed.at ("length")), 0.125));
    CHECK (trimmed.at ("fadeIn") == resized.at ("fadeIn"));
    CHECK (trimmed.at ("fadeOut") == resized.at ("fadeOut"));
    CHECK (number (trimmed.at ("fadeIn")) + number (trimmed.at ("fadeOut")) <= 0.125 + 1.0e-9);

    // Extending again: the stored fades fit and are reported unchanged, as after clip.resize back.
    const auto extended = f.run ("clip.setStart", {{"clipId", a}, {"start", 0}}).at ("clip");
    CHECK (juce::exactlyEqual (number (extended.at ("fadeIn")), 0.125));
    CHECK (juce::exactlyEqual (number (extended.at ("fadeOut")), 0.125));
}

// T-094: audio clip fades follow tempo changes; clip.setOffset keeps a real clip.
// AC1: a 1-beat fade-in at 120 BPM is still 1 beat at 60 BPM (project.get and the render).
// AC2: clip.setOffset leaving no more than the minimum clip length returns invalid_params.
// AC3: tempo change + fade change is undoable step by step.

namespace
{
json firstClip (Fixture& f)
{
    return f.projectJson().at ("tracks").at (0).at ("clips").at (0);
}
} // namespace

TEST_CASE ("T-094 AC1 a 1-beat fade-in stays 1 beat after a tempo change from 120 to 60 BPM", "[audio-clip][tempo]")
{
    Fixture f;
    REQUIRE (juce::exactlyEqual (number (call (f.dispatcher, "transport.get").at ("tempoBpm")), 120.0));
    const auto source = cosine (2.0);
    const auto clipId = f.import (f.writeSource ("cosine.wav", source), 0).at ("id"); // 4 beats at 120 BPM
    f.run ("clip.setFades", {{"clipId", clipId}, {"fadeIn", 1}});
    f.run ("transport.setTempo", {{"tempoBpm", 60}});

    const auto clip = firstClip (f);
    CHECK (juce::exactlyEqual (number (clip.at ("fadeIn")), 1.0));
    CHECK (juce::exactlyEqual (number (clip.at ("fadeOut")), 0.0));
    CHECK (juce::exactlyEqual (number (clip.at ("length")), 2.0)); // the audio keeps its length in seconds

    // At 60 BPM one beat is 1 s = 48000 samples: silence at the start, a linear ramp over the whole second (at
    // 120 BPM it would end after 24000 samples), then the unfaded source.
    const auto rendered = f.render (0.0, 1.5, "fade-in-60bpm");
    constexpr int fadeLength = 48000;
    CHECK (std::abs (rendered.getSample (0, 0)) < 1.0e-6f);
    double previous = 0.0;
    for (int part = 0; part < 8; ++part)
    {
        const auto rms = rmsOf (rendered, part * fadeLength / 8, fadeLength / 8);
        INFO ("part " << part << " rms " << rms);
        CHECK (rms > previous);
        previous = rms;
    }
    // The gain follows i / fadeLength (checked where the source is loud enough for a precise ratio).
    float maxGainError = 0.0f;
    for (int i = 0; i < fadeLength; ++i)
    {
        const auto expected = centreGain * source.getSample (0, i);
        if (std::abs (expected) < 0.2f)
            continue;
        const auto gain = rendered.getSample (0, i) / expected;
        maxGainError = std::max (maxGainError, std::abs (gain - static_cast<float> (i) / fadeLength));
    }
    CHECK (maxGainError < 0.01f);
    CHECK (maxDiffFromSource (rendered, fadeLength, source, fadeLength, 24000) < sampleTolerance);

    // Saved and opened again: still 1 beat at 60 BPM.
    const auto folder = f.testEngine.tempDir().file ("tempo-fades.vibe");
    call (f.dispatcher, "project.save", {{"path", pathOf (folder)}});
    call (f.dispatcher, "project.new");
    call (f.dispatcher, "project.open", {{"path", pathOf (folder)}});
    pumpMessageLoop();
    CHECK (juce::exactlyEqual (number (call (f.dispatcher, "transport.get").at ("tempoBpm")), 60.0));
    CHECK (firstClip (f) == clip);
    const auto reopened = f.render (0.0, 1.5, "fade-in-60bpm-reopened");
    REQUIRE (reopened.getNumSamples() == rendered.getNumSamples());
    float maxReopenedDiff = 0.0f;
    for (int i = 0; i < rendered.getNumSamples(); ++i)
        maxReopenedDiff = std::max (maxReopenedDiff, std::abs (reopened.getSample (0, i) - rendered.getSample (0, i)));
    CHECK (maxReopenedDiff < 1.0e-6f);
}

TEST_CASE ("T-094 AC1 fades that no longer fit after a tempo change shrink as after a resize and come back",
           "[audio-clip][tempo]")
{
    Fixture f;
    const auto clipId = f.import (f.writeSource ("cosine.wav", cosine (2.0)), 0).at ("id"); // 4 beats
    f.run ("clip.setFades", {{"clipId", clipId}, {"fadeIn", 1}, {"fadeOut", 3}});

    // At 60 BPM the clip is 2 beats long: the stored 1 + 3 beats are scaled down proportionally to fit.
    f.run ("transport.setTempo", {{"tempoBpm", 60}});
    auto clip = firstClip (f);
    CHECK (juce::exactlyEqual (number (clip.at ("length")), 2.0));
    CHECK (juce::exactlyEqual (number (clip.at ("fadeIn")), 0.5));
    CHECK (juce::exactlyEqual (number (clip.at ("fadeOut")), 1.5));

    // Back at 120 BPM the stored fades in beats are unchanged.
    f.run ("transport.setTempo", {{"tempoBpm", 120}});
    clip = firstClip (f);
    CHECK (juce::exactlyEqual (number (clip.at ("fadeIn")), 1.0));
    CHECK (juce::exactlyEqual (number (clip.at ("fadeOut")), 3.0));

    // Another tempo; clip.resize and clip.setStart still treat the stored fades as before (shrink to fit).
    f.run ("transport.setTempo", {{"tempoBpm", 90}});
    clip = firstClip (f);
    CHECK (juce::exactlyEqual (number (clip.at ("length")), 3.0));
    CHECK (std::abs (number (clip.at ("fadeIn")) - 0.75) < 1.0e-9);
    CHECK (std::abs (number (clip.at ("fadeOut")) - 2.25) < 1.0e-9);
    f.run ("clip.setFades", {{"clipId", clipId}, {"fadeIn", 0.5}, {"fadeOut", 0.5}});
    const auto resized = f.run ("clip.resize", {{"clipId", clipId}, {"length", 0.5}}).at ("clip");
    CHECK (std::abs (number (resized.at ("fadeIn")) - 0.25) < 1.0e-9);
    CHECK (std::abs (number (resized.at ("fadeOut")) - 0.25) < 1.0e-9);
    f.run ("edit.undo", json::object());
    const auto trimmed = f.run ("clip.setStart", {{"clipId", clipId}, {"start", 2.5}}).at ("clip");
    CHECK (trimmed.at ("fadeIn") == resized.at ("fadeIn"));
    CHECK (trimmed.at ("fadeOut") == resized.at ("fadeOut"));

    // A time signature change does not touch the fades and adds no fade change to its undo step.
    const auto before = f.projectJson();
    f.run ("transport.setTimeSignature", {{"numerator", 3}, {"denominator", 4}});
    auto after = f.projectJson();
    CHECK (after.at ("tracks") == before.at ("tracks"));
    f.run ("edit.undo", json::object());
    CHECK (f.projectJson() == before);
}

TEST_CASE ("T-094 AC2 clip.setOffset leaving no more than the minimum clip length returns invalid_params",
           "[audio-clip]")
{
    Fixture f;
    const auto clipId = f.import (f.writeSource ("ramp.wav", rampedSine()), 0).at ("id"); // 0.5 beat
    const auto before = f.projectJson();
    const auto steps = f.undoSteps();

    using vibe::model::minClipLengthBeats;
    for (const double remaining : {minClipLengthBeats, 0.5 * minClipLengthBeats, 0.0})
    {
        INFO ("remaining " << remaining);
        const auto result =
            callExpectingError (f.dispatcher, "clip.setOffset", {{"clipId", clipId}, {"offset", 0.5 - remaining}},
                                ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.offset");
    }
    CHECK (f.projectJson() == before);
    CHECK (f.undoSteps() == steps);

    // A clip that can still be split (both parts longer than the minimum) is fine.
    const auto shifted = f.run ("clip.setOffset", {{"clipId", clipId}, {"offset", 0.5 - 1.0e-3}}).at ("clip");
    CHECK (std::abs (number (shifted.at ("length")) - 1.0e-3) < 1.0e-9);
    f.run ("clip.split", {{"clipId", clipId}, {"beat", 5.0e-4}});
}

TEST_CASE ("T-094 AC3 tempo change and fade change are undoable step by step", "[audio-clip][tempo][undo]")
{
    Fixture f;
    const auto clipId = f.import (f.writeSource ("cosine.wav", cosine (2.0)), 0).at ("id");
    std::vector<json> states{f.projectJson()};
    const auto steps = f.undoSteps();

    const std::vector<std::pair<std::string, json>> changes{
        {"clip.setFades", {{"clipId", clipId}, {"fadeIn", 1}}},
        {"transport.setTempo", {{"tempoBpm", 60}}},
        {"clip.setFades", {{"clipId", clipId}, {"fadeOut", 0.5}}},
        {"transport.setTempo", {{"tempoBpm", 150}}},
    };
    for (const auto& [method, params] : changes)
    {
        f.run (method, params);
        states.push_back (f.projectJson());
        const auto clip = states.back().at ("tracks").at (0).at ("clips").at (0);
        INFO (method << " -> " << clip.dump());
        CHECK (juce::exactlyEqual (number (clip.at ("fadeIn")), 1.0));
    }
    CHECK (f.undoSteps() == steps + static_cast<int> (changes.size()));
    CHECK (juce::exactlyEqual (number (states.back().at ("tracks").at (0).at ("clips").at (0).at ("fadeOut")), 0.5));

    for (auto i = changes.size(); i-- > 0;)
    {
        INFO ("undo " << changes[i].first);
        CHECK (f.run ("edit.undo", json::object()).at ("description") == changes[i].first);
        CHECK (f.projectJson() == states[i]);
    }
    for (std::size_t i = 0; i < changes.size(); ++i)
    {
        INFO ("redo " << changes[i].first);
        CHECK (f.run ("edit.redo", json::object()).at ("description") == changes[i].first);
        CHECK (f.projectJson() == states[i + 1]);
    }
}
