// T-045: built-in instruments - the Sampler (Vibe's BuiltinSamplerPlugin, pluginId "sampler") next to the built-in
// synth. AC1: a sine sample with root C4 played at C5 renders an octave higher (fundamental ratio 2.0 +- 0.01). AC2: a
// drum-kit mapping of three samples on C1, D1, F#1 (MIDI 24, 26, 30; 60 = C4) renders a golden for a
//      one-bar pattern.
// AC3: sampler sounds survive project.save / project.open with the source files deleted (same golden).
// AC4: sampler.setSounds is undoable (one step; see also the generic undo table in CommandDispatcherTests.cpp).
// Realtime safety (review blocker, docs/reports/T-045.md): the audio callback neither allocates nor frees sound
// data; more notes than voices steal voices; sound sets are freed on the message thread after the audio side hands
// them back; changing sounds during real-time playback keeps playing.

#include "support/AllocationCounter.h"
#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Sampler.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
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
constexpr int noteC1 = 24; // 60 = C4 (Note.json)
constexpr int noteD1 = 26;
constexpr int noteFSharp1 = 30;
constexpr int noteC4 = 60;
constexpr int noteC5 = 72;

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

/** Deterministic white noise in -1..1 (32-bit LCG), identical on every platform. */
class Noise
{
public:
    float next()
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<float> (static_cast<double> (state >> 8) / static_cast<double> (1u << 23) - 1.0);
    }

private:
    std::uint32_t state = 12345u;
};

/** The three drum samples of AC2/AC3 (48 kHz mono): a 60 Hz kick with a 50 ms decay, a noise+200 Hz snare with a
    40 ms decay and a short noise hi-hat (10 ms decay), each 0.25 s. */
juce::AudioBuffer<float> drumSample (int kind)
{
    constexpr int length = 12000;
    juce::AudioBuffer<float> buffer (1, length);
    Noise noise;
    for (int i = 0; i < length; ++i)
    {
        const auto t = static_cast<double> (i) / renderRate;
        double value = 0.0;
        switch (kind)
        {
        case 0:
            value = 0.8 * std::exp (-t / 0.05) * std::sin (juce::MathConstants<double>::twoPi * 60.0 * t);
            break;
        case 1:
            value = std::exp (-t / 0.04) *
                    (0.3 * std::sin (juce::MathConstants<double>::twoPi * 200.0 * t) + 0.3 * noise.next());
            break;
        default:
            value = 0.4 * std::exp (-t / 0.01) * noise.next();
            break;
        }
        buffer.setSample (0, i, static_cast<float> (value));
    }
    return buffer;
}

/** Project with one MIDI track ("Kit") holding a Sampler; sample files in a temporary folder. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir sources;
    std::string track;
    std::string sampler;

    explicit Fixture (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : testEngine (audioDevice)
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Kit"}})
                    .at ("track")
                    .at ("id")
                    .get<std::string>();
        pumpMessageLoop();
        const auto added = call (dispatcher, "device.addInstrument", {{"trackId", track}, {"pluginId", "sampler"}});
        sampler = added.at ("device").at ("id").get<std::string>();
        pumpMessageLoop();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    vibe::audio::BuiltinSamplerPlugin& plugin()
    {
        const auto location = vibe::model::findDevice (edit(), sampler);
        REQUIRE (location);
        auto* plugin = vibe::model::asSampler (*location->plugin);
        REQUIRE (plugin != nullptr);
        return *plugin;
    }

    json setSounds (const json& sounds)
    {
        auto result = call (dispatcher, "sampler.setSounds", {{"deviceId", sampler}, {"sounds", sounds}});
        pumpMessageLoop();
        CHECK (result.at ("deviceId") == sampler);
        return result.at ("sounds");
    }

    json sounds() { return call (dispatcher, "sampler.getSounds", {{"deviceId", sampler}}).at ("sounds"); }

    /** A MIDI clip from beat 0 with the given notes {pitch, start, length}, velocity 127. */
    void addClip (double lengthBeats, const std::vector<std::tuple<int, double, double>>& notes)
    {
        const auto clip =
            call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", lengthBeats}})
                .at ("clip")
                .at ("id")
                .get<std::string>();
        json list = json::array();
        for (const auto& [pitch, start, length] : notes)
            list.push_back ({{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", 127}});
        call (dispatcher, "notes.add", {{"clipId", clip}, {"notes", list}});
        pumpMessageLoop();
    }

    /** Writes the three drum samples (kick, snare, hat) and returns the drum-kit mapping C1, D1, F#1. */
    json drumKit()
    {
        const char* const names[] = {"kick.wav", "snare.wav", "hat.wav"};
        const int notes[] = {noteC1, noteD1, noteFSharp1};
        json kit = json::array();
        for (int i = 0; i < 3; ++i)
        {
            const auto file = sources.file (names[i]);
            REQUIRE (vibe::test::writeWav (file, drumSample (i), renderRate, 16));
            kit.push_back ({{"filePath", pathOf (file)},
                            {"rootNote", notes[i]},
                            {"lowNote", notes[i]},
                            {"highNote", notes[i]},
                            {"gainDb", i == 2 ? -3.0 : 0.0}});
        }
        return kit;
    }
};

/** 16-bit (or float) master render of 0..seconds, both channels. */
juce::AudioBuffer<float> renderMaster (Fixture& f, const juce::File& file, double seconds, int bitDepth = 16)
{
    vibe::RenderOptions options;
    options.sampleRate = renderRate;
    options.blockSize = 512;
    options.bitDepth = bitDepth;
    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds));
    const auto render = vibe::renderToWav (f.edit(), range, file, options);
    INFO (render.error);
    REQUIRE (render.ok);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    REQUIRE (reader->numChannels == 2);
    juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer;
}

float peakOf (const juce::AudioBuffer<float>& buffer)
{
    float peak = 0.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        peak = std::max (peak, buffer.getMagnitude (ch, 0, buffer.getNumSamples()));
    return peak;
}

/** Fundamental from upward zero crossings (linearly interpolated) in samples [start, end) of channel 0. */
double zeroCrossingFrequency (const juce::AudioBuffer<float>& buffer, int start, int end)
{
    std::vector<double> crossings;
    for (int i = start + 1; i < end; ++i)
    {
        const auto previous = static_cast<double> (buffer.getSample (0, i - 1));
        const auto current = static_cast<double> (buffer.getSample (0, i));
        if (previous < 0.0 && current >= 0.0)
            crossings.push_back ((i - 1) + previous / (previous - current));
    }
    if (crossings.size() < 2)
        return 0.0;
    return static_cast<double> (crossings.size() - 1) * renderRate / (crossings.back() - crossings.front());
}

/** Left and right must be identical (centred mono source); the golden stores one channel (ADR-016). */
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

const char* const drumGolden = "sampler-drumkit-c1-d1-fsharp1-1bar-240bpm-mono-16bit.wav";
constexpr double drumBarSeconds = 1.0; // one 4/4 bar at 240 BPM

/** One bar at 240 BPM: kick on beats 1 and 3, snare on 2 and 4, hi-hat on every eighth. */
void addDrumPattern (Fixture& f)
{
    call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 240}});
    std::vector<std::tuple<int, double, double>> notes;
    for (const double beat : {0.0, 2.0})
        notes.emplace_back (noteC1, beat, 0.5);
    for (const double beat : {1.0, 3.0})
        notes.emplace_back (noteD1, beat, 0.5);
    for (int eighth = 0; eighth < 8; ++eighth)
        notes.emplace_back (noteFSharp1, eighth * 0.5, 0.25);
    f.addClip (4.0, notes);
}

/** C5 (or `pitch`) for 1 s at 120 BPM played on a sampler holding a 2 s sine at C4's frequency, recorded at
    `fileRate`; returns the render's fundamental in the steady part (0.1..0.9 s). */
double renderedFundamental (int pitch, double fileRate)
{
    Fixture f;
    const auto wav = f.sources.file ("sine-c4.wav");
    REQUIRE (vibe::test::writeWav (wav, vibe::test::sineBuffer (2.0, 261.6255653005986, fileRate, 1), fileRate, 16));
    f.setSounds (json::array ({{{"filePath", pathOf (wav)}, {"rootNote", noteC4}}}));
    f.addClip (2.0, {{pitch, 0.0, 2.0}});
    const auto output = renderMaster (f, f.testEngine.tempDir().file ("sine.wav"), 1.0, 32);
    REQUIRE (peakOf (output) > 0.1f);
    return zeroCrossingFrequency (output, static_cast<int> (0.1 * renderRate), static_cast<int> (0.9 * renderRate));
}
} // namespace

TEST_CASE ("T-045 the sampler is a built-in instrument next to the synth", "[commands][devices][sampler]")
{
    Fixture f;
    const auto plugins = call (f.dispatcher, "plugins.list").at ("plugins");
    REQUIRE (plugins.size() >= 2);
    CHECK (plugins[0].at ("id") == "synth"); // the T-017 synth (Vibe's BuiltinSynthPlugin, ADR-029) stays first
    CHECK (plugins[1] == json ({{"id", "sampler"},
                                {"name", "Sampler"},
                                {"vendor", "Vibe DAW"},
                                {"format", "builtin"},
                                {"category", "instrument"},
                                {"builtIn", true}}));

    const auto devices = call (f.dispatcher, "project.get").at ("tracks")[0].at ("devices");
    REQUIRE (devices.size() == 1);
    CHECK (devices[0] == json ({{"id", f.sampler},
                                {"kind", "builtin"},
                                {"pluginId", "sampler"},
                                {"name", "Sampler"},
                                {"bypassed", false}}));
    CHECK (f.sounds() == json::array());
    // The sampler has no automatable parameters; its samples are set with sampler.setSounds.
    CHECK (call (f.dispatcher, "device.listParameters", {{"deviceId", f.sampler}}).at ("parameters") == json::array());

    // The built-in synth is unchanged: its level parameter (ADR-066) is still there, before those of T-128.
    const auto synth = call (f.dispatcher, "device.addInstrument", {{"trackId", f.track}, {"pluginId", "synth"}});
    CHECK (synth.at ("replacedDeviceId") == f.sampler);
    const auto parameters =
        call (f.dispatcher, "device.listParameters", {{"deviceId", synth.at ("device").at ("id")}}).at ("parameters");
    REQUIRE (parameters.size() == 22);
    CHECK (parameters[0].at ("id") == "level");

    // An empty sampler is silent.
    call (f.dispatcher, "edit.undo");
    f.addClip (1.0, {{noteC4, 0.0, 1.0}});
    CHECK (juce::exactlyEqual (peakOf (renderMaster (f, f.testEngine.tempDir().file ("empty.wav"), 0.5)), 0.0f));
}

TEST_CASE ("T-045 AC1 a sine sample at root C4 played at C5 renders an octave higher", "[render][sampler]")
{
    // Same sample rate as the render, and a 44.1 kHz file (the sampler converts the rate).
    for (const double fileRate : {48000.0, 44100.0})
    {
        DYNAMIC_SECTION ("file at " << fileRate << " Hz")
        {
            const auto atC4 = renderedFundamental (noteC4, fileRate);
            const auto atC5 = renderedFundamental (noteC5, fileRate);
            INFO ("C4 " << atC4 << " Hz, C5 " << atC5 << " Hz");
            CHECK (std::abs (atC4 - 261.63) < 1.0);
            CHECK (std::abs (atC5 / atC4 - 2.0) <= 0.01);
            CHECK (std::abs (atC5 - 523.25) < 2.0);
        }
    }
}

TEST_CASE ("T-045 AC2 a drum kit on C1, D1 and F#1 renders a golden for a one-bar pattern", "[golden][render][sampler]")
{
    Fixture f;
    const auto sounds = f.setSounds (f.drumKit());
    REQUIRE (sounds.size() == 3);
    CHECK (sounds[0].at ("name") == "kick");
    CHECK (sounds[1].at ("name") == "snare");
    CHECK (sounds[2].at ("name") == "hat");
    CHECK (sounds[2].at ("rootNote") == noteFSharp1);
    CHECK (sounds[2].at ("lowNote") == noteFSharp1);
    CHECK (sounds[2].at ("highNote") == noteFSharp1);
    CHECK (sounds[2].at ("gainDb") == -3.0);
    for (const auto& sound : sounds)
        CHECK (sound.at ("audioFile").get<std::string>().rfind ("audio/", 0) == 0);
    CHECK (f.sounds() == sounds);

    addDrumPattern (f);
    const auto output = renderMaster (f, f.testEngine.tempDir().file ("kit-stereo.wav"), drumBarSeconds);
    REQUIRE (peakOf (output) > 0.1f);
    checkGolden (monoGoldenCandidate (output, f.testEngine.tempDir().file ("kit-mono.wav")), drumGolden);
}

TEST_CASE ("T-045 AC2 a key outside every sample's range is silent; each key plays only its sample",
           "[render][sampler]")
{
    Fixture f;
    f.setSounds (f.drumKit());
    // C4, between D1 and F#1 (E1 = 28) and just below C1: no sample is mapped there.
    f.addClip (4.0, {{noteC4, 0.0, 1.0}, {28, 1.0, 1.0}, {noteC1 - 1, 2.0, 1.0}});
    CHECK (juce::exactlyEqual (peakOf (renderMaster (f, f.testEngine.tempDir().file ("unmapped.wav"), 2.0)), 0.0f));
}

TEST_CASE ("T-045 AC3 sampler sounds survive save and open with the source files deleted",
           "[golden][render][sampler][project]")
{
    Fixture f;
    const auto sounds = f.setSounds (f.drumKit());
    addDrumPattern (f);
    const auto before = renderMaster (f, f.testEngine.tempDir().file ("before-stereo.wav"), drumBarSeconds);
    checkGolden (monoGoldenCandidate (before, f.testEngine.tempDir().file ("before-mono.wav")), drumGolden);

    vibe::test::TempDir dir;
    const auto folder = dir.file ("kit.vibe");
    call (f.dispatcher, "project.save", {{"path", pathOf (folder)}});
    pumpMessageLoop();
    CHECK (call (f.dispatcher, "project.get").at ("dirty") == false);
    for (const auto& sound : sounds)
        CHECK (folder.getChildFile (juce::String (sound.at ("audioFile").get<std::string>())).existsAsFile());

    // The imported originals are gone; the project folder holds its own copies.
    REQUIRE (f.sources.path().deleteRecursively());
    REQUIRE_FALSE (f.sources.file ("kick.wav").exists());

    call (f.dispatcher, "project.open", {{"path", pathOf (folder)}});
    pumpMessageLoop (200);
    CHECK (call (f.dispatcher, "project.get").at ("dirty") == false);
    CHECK (f.sounds() == sounds);

    // Rendered right after open, without running the message loop first.
    const auto after = renderMaster (f, f.testEngine.tempDir().file ("after-stereo.wav"), drumBarSeconds);
    checkGolden (monoGoldenCandidate (after, f.testEngine.tempDir().file ("after-mono.wav")), drumGolden);

    // Reusing a stored file by its project path (audio/<sha256>.wav) keeps it without the original.
    const auto kept = f.setSounds (json::array (
        {{{"filePath", sounds[0].at ("audioFile")}, {"rootNote", noteC1}, {"lowNote", noteC1}, {"highNote", noteC1}}}));
    REQUIRE (kept.size() == 1);
    CHECK (kept[0] == sounds[0]);
}

TEST_CASE ("T-045 AC4 sampler.setSounds is undoable", "[commands][undo][sampler]")
{
    Fixture f;
    const auto kit = f.drumKit();
    addDrumPattern (f);

    const auto first = f.setSounds (json::array ({kit[0]}));
    const auto kickOnly = renderMaster (f, f.testEngine.tempDir().file ("kick.wav"), drumBarSeconds);
    REQUIRE (peakOf (kickOnly) > 0.1f);

    const auto all = f.setSounds (kit);
    REQUIRE (all.size() == 3);
    const auto history = call (f.dispatcher, "edit.getHistory");

    // Setting the same sounds again changes nothing and adds no undo step.
    CHECK (f.setSounds (kit) == all);
    CHECK (call (f.dispatcher, "edit.getHistory") == history);

    CHECK (call (f.dispatcher, "edit.undo") == json ({{"applied", true}, {"description", "sampler.setSounds"}}));
    CHECK (f.sounds() == first);
    // Rendered without running the message loop: the render loads the restored sounds itself.
    const auto undone = renderMaster (f, f.testEngine.tempDir().file ("undone.wav"), drumBarSeconds);
    CHECK (vibe::test::compareAudioFiles (f.testEngine.tempDir().file ("undone.wav"),
                                          f.testEngine.tempDir().file ("kick.wav"))
               .equal);

    CHECK (call (f.dispatcher, "edit.redo") == json ({{"applied", true}, {"description", "sampler.setSounds"}}));
    CHECK (f.sounds() == all);
    const auto redone = renderMaster (f, f.testEngine.tempDir().file ("redone-stereo.wav"), drumBarSeconds);
    checkGolden (monoGoldenCandidate (redone, f.testEngine.tempDir().file ("redone-mono.wav")), drumGolden);

    // Undo twice: back to the empty sampler, which is silent.
    call (f.dispatcher, "edit.undo");
    CHECK (call (f.dispatcher, "edit.undo") == json ({{"applied", true}, {"description", "sampler.setSounds"}}));
    CHECK (f.sounds() == json::array());
    CHECK (juce::exactlyEqual (peakOf (renderMaster (f, f.testEngine.tempDir().file ("silent.wav"), drumBarSeconds)),
                               0.0f));
}

TEST_CASE ("T-045 sampler.setSounds validates every sound before changing anything", "[commands][sampler]")
{
    Fixture f;
    const auto kit = f.drumKit();
    const auto synthTrack = call (f.dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id");
    const auto synth = call (f.dispatcher, "device.addInstrument", {{"trackId", synthTrack}}).at ("device").at ("id");
    const auto current = f.setSounds (json::array ({kit[0]}));
    const auto history = call (f.dispatcher, "edit.getHistory");
    const auto set = [&f] (const json& sounds, ErrorCode expected)
    {
        return callExpectingError (f.dispatcher, "sampler.setSounds", {{"deviceId", f.sampler}, {"sounds", sounds}},
                                   expected);
    };

    SECTION ("unknown device")
    {
        callExpectingError (f.dispatcher, "sampler.setSounds", {{"deviceId", "12345"}, {"sounds", json::array()}},
                            ErrorCode::deviceNotFound);
        callExpectingError (f.dispatcher, "sampler.getSounds", {{"deviceId", "12345"}}, ErrorCode::deviceNotFound);
    }
    SECTION ("not a sampler")
    {
        const auto result =
            callExpectingError (f.dispatcher, "sampler.setSounds", {{"deviceId", synth}, {"sounds", json::array()}},
                                ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.deviceId");
        CHECK (callExpectingError (f.dispatcher, "sampler.getSounds", {{"deviceId", synth}}, ErrorCode::invalidParams)
                   .error()
                   .data.at ("path") == "params.deviceId");
    }
    SECTION ("missing file (after a valid one)")
    {
        const auto missing = pathOf (f.sources.file ("missing.wav"));
        const auto result = set (json::array ({kit[1], {{"filePath", missing}}}), ErrorCode::notFound);
        CHECK (result.error().data.at ("path") == missing);
    }
    SECTION ("relative path")
    {
        CHECK (set (json::array ({{{"filePath", "kick.wav"}}}), ErrorCode::invalidParams).error().data.at ("path") ==
               "params.sounds[0].filePath");
    }
    SECTION ("a store path the project does not have")
    {
        const std::string unknown = "audio/" + std::string (64, 'a') + ".wav";
        set (json::array ({{{"filePath", unknown}}}), ErrorCode::notFound);
    }
    SECTION ("not an audio file")
    {
        const auto text = f.sources.file ("notes.txt");
        REQUIRE (text.replaceWithText ("not audio"));
        CHECK (set (json::array ({kit[1], {{"filePath", pathOf (text)}}}), ErrorCode::invalidParams)
                   .error()
                   .data.at ("path") == "params.sounds[1].filePath");
    }
    SECTION ("lowNote above highNote")
    {
        auto sound = kit[1];
        sound["lowNote"] = 50;
        sound["highNote"] = 40;
        CHECK (set (json::array ({sound}), ErrorCode::invalidParams).error().data.at ("path") ==
               "params.sounds[0].lowNote");
    }
    SECTION ("note and gain out of range (schema)")
    {
        auto sound = kit[1];
        sound["rootNote"] = 128;
        set (json::array ({sound}), ErrorCode::invalidParams);
        sound = kit[1];
        sound["gainDb"] = 49;
        set (json::array ({sound}), ErrorCode::invalidParams);
    }
    SECTION ("more than 64 samples")
    {
        json many = json::array();
        for (int i = 0; i < 65; ++i)
            many.push_back (kit[0]);
        CHECK (set (many, ErrorCode::invalidParams).error().data.at ("path") == "params.sounds");
    }

    CHECK (f.sounds() == current);
    CHECK (call (f.dispatcher, "edit.getHistory") == history);
}

TEST_CASE ("T-045 sampler.setSounds defaults: root C4 over the whole keyboard at 0 dB; empty list clears",
           "[commands][sampler]")
{
    Fixture f;
    const auto kit = f.drumKit();
    const auto sounds = f.setSounds (json::array ({{{"filePath", kit[0].at ("filePath")}}}));
    REQUIRE (sounds.size() == 1);
    CHECK (sounds[0].at ("rootNote") == 60);
    CHECK (sounds[0].at ("lowNote") == 0);
    CHECK (sounds[0].at ("highNote") == 127);
    CHECK (sounds[0].at ("gainDb") == 0.0);
    CHECK (sounds[0].at ("name") == "kick");
    const auto audioFile = sounds[0].at ("audioFile").get<std::string>();
    CHECK (audioFile.size() == std::string ("audio/").size() + 64 + std::string (".wav").size());

    // The same file twice is stored once.
    const auto twice = f.setSounds (json::array ({kit[0], kit[0]}));
    CHECK (twice[0].at ("audioFile") == twice[1].at ("audioFile"));
    CHECK (twice[0].at ("audioFile") == audioFile);

    CHECK (f.setSounds (json::array()) == json::array());
    CHECK (f.sounds() == json::array());
}

namespace
{
/** Runs one block of the sampler directly (as the audio thread would) and returns the block's peak. */
float processBlock (vibe::audio::BuiltinSamplerPlugin& plugin, juce::AudioBuffer<float>& buffer,
                    tracktion::MidiMessageArray& midi)
{
    const tracktion::PluginRenderContext context (&buffer, juce::AudioChannelSet::stereo(), 0, buffer.getNumSamples(),
                                                  &midi, 0.0, {}, true, false, false, false);
    plugin.applyToBuffer (context);
    midi.clear();
    return buffer.getMagnitude (0, buffer.getNumSamples());
}
} // namespace

TEST_CASE ("T-045 the sampler's audio callback does not allocate; more notes than voices steal voices",
           "[sampler][realtime]")
{
    Fixture f;
    auto kit = f.drumKit();
    // Kick and hat over the whole keyboard: every note starts two voices.
    for (auto& sound : kit)
    {
        sound["lowNote"] = 0;
        sound["highNote"] = 127;
    }
    f.setSounds (json::array ({kit[0], kit[2]}));
    auto& plugin = f.plugin();
    REQUIRE (plugin.getNumLoadedSounds() == 2);
    REQUIRE (plugin.getNumOwnedSoundSets() == 1);

    constexpr int blockSize = 512;
    plugin.initialise ({tracktion::TimePosition(), renderRate, blockSize});
    juce::AudioBuffer<float> buffer (2, blockSize);
    tracktion::MidiMessageArray midi;
    midi.reserve (256);
    const auto addNotes = [&midi] (bool on)
    {
        // 100 notes (200 voices wanted, 32 available), spread over the block.
        for (int i = 0; i < 100; ++i)
        {
            const auto note = 10 + i;
            const auto time = (i * 5) / renderRate;
            midi.addMidiMessage (on ? juce::MidiMessage::noteOn (1, note, static_cast<juce::uint8> (40 + i % 88))
                                    : juce::MidiMessage::noteOff (1, note),
                                 time, {});
        }
    };

    // Scope of the check: only the global operator new/new[] (and their nothrow/sized forms) are counted.
    // std::malloc/calloc/realloc (used by JUCE containers such as juce::Array/HeapBlock and by
    // juce::AudioBuffer::setSize) and the over-aligned operator new (std::align_val_t) are NOT counted, so a zero
    // here does not rule those out; they are covered by code review of BuiltinSampler.cpp.
    {
        // The counter sees allocations on this thread (so a zero below means something).
        const vibe::test::ScopedAllocationCount probe;
        const auto allocated = std::make_unique<int> (1);
        static int* volatile escaped = nullptr; // the allocation escapes, so it cannot be optimised away
        escaped = allocated.get();
        CHECK (probe.count() == 1);
        CHECK (escaped != nullptr);
    }

    float firstPeak = 0.0f;
    float secondPeak = 0.0f;
    {
        addNotes (true);
        const vibe::test::ScopedAllocationCount allocations;
        firstPeak = processBlock (plugin, buffer, midi);
        secondPeak = processBlock (plugin, buffer, midi);
        CHECK (allocations.count() == 0);
    }
    INFO ("peaks " << firstPeak << ", " << secondPeak);
    CHECK (std::isfinite (firstPeak));
    CHECK (firstPeak > 0.1f);
    CHECK (secondPeak > 0.0f);
    // At most 32 voices of samples peaking at 0.8 (kick) or 0.4 (hat) can sound at once.
    CHECK (firstPeak <= 32 * 0.8f);

    // New sounds while the notes play: the old set drains (voices fade out) and is handed back, then freed here.
    f.setSounds (json::array ({kit[1]}));
    CHECK (plugin.getNumLoadedSounds() == 1);
    CHECK (plugin.getNumOwnedSoundSets() == 2);
    {
        addNotes (true);
        const vibe::test::ScopedAllocationCount allocations;
        CHECK (std::isfinite (processBlock (plugin, buffer, midi))); // takes the new set, old voices fade
        for (int block = 0; block < 4; ++block)
            CHECK (std::isfinite (processBlock (plugin, buffer, midi)));
        addNotes (false);
        processBlock (plugin, buffer, midi);
        CHECK (allocations.count() == 0);
    }
    plugin.collectRetiredSoundSets();
    CHECK (plugin.getNumOwnedSoundSets() == 1);

    // A set the audio side never picked up is freed as soon as a newer one replaces it.
    f.setSounds (json::array ({kit[0]}));
    f.setSounds (json::array ({kit[2]}));
    CHECK (plugin.getNumOwnedSoundSets() == 2); // the playing set and the latest (pending) one

    // Released notes end: after the release fade the sampler is silent.
    for (int block = 0; block < 30; ++block)
        processBlock (plugin, buffer, midi);
    CHECK (juce::exactlyEqual (processBlock (plugin, buffer, midi), 0.0f));
    plugin.collectRetiredSoundSets();
    CHECK (plugin.getNumOwnedSoundSets() == 1);
}

TEST_CASE ("T-045 the cleanup timer stops when nothing is handed back and restarts on the next publish",
           "[sampler][realtime]")
{
    Fixture f;
    const auto kit = f.drumKit();
    auto& plugin = f.plugin();
    constexpr int blockSize = 512;
    plugin.initialise ({tracktion::TimePosition(), renderRate, blockSize});
    juce::AudioBuffer<float> buffer (2, blockSize);
    tracktion::MidiMessageArray midi;

    const auto pumpWhile = [] (const std::function<bool()>& condition, int maxMilliseconds)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds (maxMilliseconds);
        while (condition() && std::chrono::steady_clock::now() < end)
            pumpMessageLoop (50);
    };

    // Set A plays; set B waits in the slot and no graph processes the plugin: nothing can come back.
    f.setSounds (json::array ({kit[0]}));
    processBlock (plugin, buffer, midi); // takes A
    f.setSounds (json::array ({kit[1]}));
    REQUIRE (plugin.getNumOwnedSoundSets() == 2);
    CHECK (plugin.isCollectingRetiredSoundSets());

    // The timer gives up after a few idle ticks (4 x 250 ms) instead of polling forever; both sets stay owned.
    pumpWhile ([&plugin] { return plugin.isCollectingRetiredSoundSets(); }, 3000);
    CHECK_FALSE (plugin.isCollectingRetiredSoundSets());
    CHECK (plugin.getNumOwnedSoundSets() == 2);

    // Processing resumes: B is taken and A (no voices) is handed back, but nothing collects it until the next publish.
    processBlock (plugin, buffer, midi);
    pumpMessageLoop (300);
    CHECK_FALSE (plugin.isCollectingRetiredSoundSets());
    CHECK (plugin.getNumOwnedSoundSets() == 2);

    // The next publish frees A at once and restarts the timer (B playing, C pending).
    f.setSounds (json::array ({kit[2]}));
    CHECK (plugin.getNumOwnedSoundSets() == 2);
    CHECK (plugin.isCollectingRetiredSoundSets());

    // C is taken and B handed back: the timer frees B, then stops with only C owned.
    processBlock (plugin, buffer, midi);
    pumpWhile ([&plugin] { return plugin.getNumOwnedSoundSets() > 1 || plugin.isCollectingRetiredSoundSets(); }, 3000);
    CHECK (plugin.getNumOwnedSoundSets() == 1);
    CHECK_FALSE (plugin.isCollectingRetiredSoundSets());
}

TEST_CASE ("T-045 a note-off fades the sample out within the release time", "[render][sampler]")
{
    Fixture f;
    const auto wav = f.sources.file ("sine.wav");
    REQUIRE (
        vibe::test::writeWav (wav, vibe::test::sineBuffer (2.0, 261.6255653005986, renderRate, 1), renderRate, 16));
    f.setSounds (json::array ({{{"filePath", pathOf (wav)}, {"rootNote", noteC4}}}));
    // 120 BPM: the note lasts 0.5 s; the file 2 s.
    f.addClip (2.0, {{noteC4, 0.0, 1.0}});
    const auto output = renderMaster (f, f.testEngine.tempDir().file ("release.wav"), 1.0, 32);
    const auto noteOff = static_cast<int> (0.5 * renderRate);
    const auto releaseEnd = noteOff + static_cast<int> (vibe::audio::BuiltinSamplerPlugin::releaseSeconds * renderRate);
    CHECK (output.getMagnitude (0, noteOff - 2000, 2000) > 0.4f);
    // Tolerance for the note-off's position in the render (one 64-sample step).
    const auto silentFrom = releaseEnd + 64;
    CHECK (juce::exactlyEqual (output.getMagnitude (0, silentFrom, output.getNumSamples() - silentFrom), 0.0f));
}

TEST_CASE ("T-045 changing the sampler's sounds during real-time playback keeps playing and frees old sets",
           "[sampler][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    REQUIRE (f.testEngine.engineHost().audioDeviceError().empty());
    auto kit = f.drumKit();
    for (auto& sound : kit)
    {
        sound["lowNote"] = 0;
        sound["highNote"] = 127;
    }
    std::vector<std::tuple<int, double, double>> notes;
    for (int i = 0; i < 64; ++i)
        notes.emplace_back (noteC4, i * 0.25, 0.2);
    f.addClip (16.0, notes);
    f.setSounds (json::array ({kit[0]}));
    call (f.dispatcher, "transport.play");

    auto& plugin = f.plugin();
    double loudest = -200.0;
    for (int change = 0; change < 20; ++change)
    {
        f.setSounds (json::array ({kit[static_cast<std::size_t> (change % 3)]}));
        pumpMessageLoop (60);
        const auto meters = call (f.dispatcher, "mixer.getMeters");
        for (const auto& meter : meters.at ("tracks"))
            if (meter.at ("trackId") == f.track)
                loudest = std::max (loudest, meter.at ("peakDb").get<double>());
    }
    CHECK (call (f.dispatcher, "transport.get").at ("playing") == true);
    INFO ("loudest track peak " << loudest << " dBFS");
    CHECK (loudest > -30.0);

    // Handed-back sets are freed from the message loop: only the latest set (and at most one draining) remains.
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds (2);
    while (std::chrono::steady_clock::now() < end && plugin.getNumOwnedSoundSets() > 2)
        pumpMessageLoop (50);
    CHECK (plugin.getNumOwnedSoundSets() <= 2);
    call (f.dispatcher, "transport.stop");
}
