// T-046: built-in audio effects (EQ, compressor, reverb, delay, chorus, low/high-pass filter).
// AC1: each effect with fixed parameters renders a golden from a fixed input (one golden test per effect).
// AC2: EQ low-shelf +6 dB at 100 Hz raises a 50 Hz sine by 6 +- 0.5 dB and a 5 kHz sine by < 0.5 dB.
// AC3: compressor at -20 dB, 4:1, attack <= 1 ms, release 100 ms, no make-up: a 2 s 1 kHz 0 dBFS sine has a
//      steady-state output peak (last 500 ms) of -15.0 +- 1.5 dBFS; a -30 dBFS sine changes by < 0.5 dB.
// Also: plugins.list entries, device.addEffect, parameters (readable ids, units, plain ranges), undo, save/open.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/BuiltinEffects.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double renderRate = 48000.0;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    pumpMessageLoop (5);
    return result.value();
}

double toDb (double gain)
{
    return 20.0 * std::log10 (gain);
}

/** `seconds` of a sine (mono), `amplitude` peak. */
juce::AudioBuffer<float> sine (double seconds, double frequency, float amplitude)
{
    return vibe::test::sineBuffer (seconds, frequency, renderRate, 1, amplitude);
}

/** The fixed golden input: 0.15 s of 110 Hz (0.3) + 880 Hz (0.2) + 5 kHz (0.1), a 5 ms fade-in and fade-out,
    then the clip ends (the rest of the render shows the effect's tail). Peak about 0.55 (-5 dBFS). */
juce::AudioBuffer<float> goldenInput()
{
    const auto length = static_cast<int> (std::llround (0.15 * renderRate));
    const auto fade = static_cast<int> (std::llround (0.005 * renderRate));
    juce::AudioBuffer<float> buffer (1, length);
    for (int i = 0; i < length; ++i)
    {
        const auto t = static_cast<double> (i) / renderRate;
        const auto twoPiT = juce::MathConstants<double>::twoPi * t;
        auto value =
            0.3 * std::sin (110.0 * twoPiT) + 0.2 * std::sin (880.0 * twoPiT) + 0.1 * std::sin (5000.0 * twoPiT);
        value *= std::min ({1.0, static_cast<double> (i) / fade, static_cast<double> (length - 1 - i) / fade});
        buffer.setSample (0, i, static_cast<float> (value));
    }
    return buffer;
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;

    Fixture()
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Audio"}})
                    .at ("track")
                    .at ("id")
                    .get<std::string>();
    }

    /** Imports `buffer` (written as a 32-bit float WAV, 48 kHz unless given) at beat 0. */
    void importClip (const juce::AudioBuffer<float>& buffer, const juce::String& name, double fileRate = renderRate)
    {
        const auto wav = testEngine.tempDir().file (name + ".wav");
        REQUIRE (vibe::test::writeWav (wav, buffer, fileRate, 32));
        call (dispatcher, "clip.importAudio",
              {{"trackId", track}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
    }

    std::string addEffect (const std::string& pluginId)
    {
        return call (dispatcher, "device.addEffect", {{"trackId", track}, {"pluginId", pluginId}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    }

    json set (const std::string& device, const std::string& parameter, double value)
    {
        const auto result = call (dispatcher, "device.setParameter",
                                  {{"deviceId", device}, {"parameterId", parameter}, {"value", value}})
                                .at ("parameter");
        INFO (result.dump());
        CHECK (juce::exactlyEqual (result.at ("value").get<double>(), value)); // reported exactly as given
        return result;
    }

    json parameters (const std::string& device)
    {
        return call (dispatcher, "device.listParameters", {{"deviceId", device}}).at ("parameters");
    }

    /** Renders 0 .. seconds of the master (48 kHz unless given, 32-bit float, block 512), both channels. */
    juce::AudioBuffer<float> render (double seconds, const juce::String& name, double rate = renderRate)
    {
        const auto file = testEngine.tempDir().file (name + ".wav");
        vibe::RenderOptions options;
        options.sampleRate = rate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds));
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
};

/** Peak of both channels from `fromSeconds` to `toSeconds`. */
double peakBetween (const juce::AudioBuffer<float>& buffer, double fromSeconds, double toSeconds)
{
    const auto from = static_cast<int> (std::llround (fromSeconds * renderRate));
    const auto to = std::min (buffer.getNumSamples(), static_cast<int> (std::llround (toSeconds * renderRate)));
    REQUIRE (to > from);
    double peak = 0.0;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        peak = std::max (peak, static_cast<double> (buffer.getMagnitude (ch, from, to - from)));
    return peak;
}

/** Compares `channels` channels of `rendered` (16-bit) with tests/goldens/<goldenName>. */
void checkGolden (Fixture& f, const juce::AudioBuffer<float>& rendered, int channels, const juce::String& goldenName)
{
    juce::AudioBuffer<float> out (channels, rendered.getNumSamples());
    for (int ch = 0; ch < channels; ++ch)
        out.copyFrom (ch, 0, rendered, ch, 0, rendered.getNumSamples());
    const auto file =
        f.testEngine.tempDir().file (goldenName.upToLastOccurrenceOf (".", false, false) + "-candidate.wav");
    REQUIRE (vibe::test::writeWav (file, out, renderRate, 16));
    const auto result = vibe::test::compareWithGolden (file, goldenName);
    if (result.updated)
        WARN (result.message);
    INFO (result.message);
    CHECK (result.passed);
}

/** Renders the golden input through one effect with fixed parameters and compares with the golden. */
void goldenTest (const std::string& pluginId, const std::map<std::string, double>& settings, int channels,
                 const juce::String& goldenName)
{
    Fixture f;
    f.importClip (goldenInput(), "golden-input");
    const auto device = f.addEffect (pluginId);
    for (const auto& [parameter, value] : settings)
        f.set (device, parameter, value);

    const auto rendered = f.render (0.4, goldenName);
    // The effect did something: the render differs from the dry input.
    const auto dry = goldenInput();
    float difference = 0.0f;
    for (int i = 0; i < dry.getNumSamples(); ++i)
        difference = std::max (difference, std::abs (rendered.getSample (0, i) - dry.getSample (0, i)));
    CHECK (difference > 1.0e-3f);
    checkGolden (f, rendered, channels, goldenName);
}

struct ExpectedParameter
{
    std::string id;
    std::string unit;
    double min;
    double max;
    double defaultValue;
};

const std::map<std::string, std::vector<ExpectedParameter>>& expectedParameters()
{
    static const std::map<std::string, std::vector<ExpectedParameter>> expected{
        {"eq",
         {{"lowShelfFreq", "Hz", 20, 20000, 80},
          {"lowShelfGain", "dB", -20, 20, 0},
          {"lowShelfQ", "", 0.1, 4, 0.70710678},
          {"mid1Freq", "Hz", 20, 20000, 3000},
          {"mid1Gain", "dB", -20, 20, 0},
          {"mid1Q", "", 0.1, 4, 0.5},
          {"mid2Freq", "Hz", 20, 20000, 5000},
          {"mid2Gain", "dB", -20, 20, 0},
          {"mid2Q", "", 0.1, 4, 0.5},
          {"highShelfFreq", "Hz", 20, 20000, 17000},
          {"highShelfGain", "dB", -20, 20, 0},
          {"highShelfQ", "", 0.1, 4, 0.70710678}}},
        {"compressor",
         {{"threshold", "dB", -60, 0, -20},
          {"ratio", "", 1, 20, 4},
          {"attack", "ms", 0.1, 100, 10},
          {"release", "ms", 10, 1000, 100},
          {"makeup", "dB", 0, 24, 0}}},
        {"reverb",
         {{"size", "%", 0, 100, 50},
          {"damping", "%", 0, 100, 50},
          {"width", "%", 0, 100, 100},
          {"mix", "%", 0, 100, 25}}},
        {"delay",
         {{"time", "ms", 1, 2000, 250},
          {"sync", "", 0, 1, 0},
          {"noteValue", "", 0, 17, 9},
          {"feedback", "%", 0, 95, 35},
          {"mix", "%", 0, 100, 30}}},
        {"chorus", {{"rate", "Hz", 0.05, 5, 0.8}, {"depth", "ms", 0, 10, 3}, {"mix", "%", 0, 100, 50}}},
        {"filter", {{"mode", "", 0, 1, 0}, {"cutoff", "Hz", 20, 20000, 1000}, {"resonance", "", 0.5, 10, 0.707}}},
    };
    return expected;
}

bool near (double a, double b)
{
    return std::abs (a - b) <= 1.0e-5 * std::max (1.0, std::abs (b));
}
} // namespace

TEST_CASE ("T-046 plugins.list lists the built-in effects as built-in effects after the synth",
           "[devices][effects][plugins]")
{
    Fixture f;
    const auto plugins = call (f.dispatcher, "plugins.list").at ("plugins");
    const std::vector<std::pair<std::string, std::string>> effects{{"eq", "EQ"},         {"compressor", "Compressor"},
                                                                   {"reverb", "Reverb"}, {"delay", "Delay"},
                                                                   {"chorus", "Chorus"}, {"filter", "Filter"}};
    for (const auto& [id, name] : effects)
    {
        const auto entry =
            std::find_if (plugins.begin(), plugins.end(), [&id] (const json& p) { return p.at ("id") == id; });
        INFO (id);
        REQUIRE (entry != plugins.end());
        CHECK (entry->at ("name") == name);
        CHECK (entry->at ("format") == "builtin");
        CHECK (entry->at ("category") == "effect");
        CHECK (entry->at ("builtIn") == true);
        CHECK (entry->at ("vendor") == "Vibe DAW");
    }
    CHECK (plugins.at (0).at ("id") == "synth");
}

TEST_CASE ("T-046 device.addEffect adds each built-in effect; parameters have readable ids, units and plain ranges",
           "[devices][effects][parameters]")
{
    for (const auto& [pluginId, expected] : expectedParameters())
    {
        DYNAMIC_SECTION (pluginId)
        {
            Fixture f;
            const auto added = call (f.dispatcher, "device.addEffect", {{"trackId", f.track}, {"pluginId", pluginId}});
            CHECK (added.at ("device").at ("kind") == "builtin");
            CHECK (added.at ("device").at ("pluginId") == pluginId);
            const auto device = added.at ("device").at ("id").get<std::string>();

            const auto parameters = f.parameters (device);
            REQUIRE (parameters.size() == expected.size());
            for (std::size_t i = 0; i < expected.size(); ++i)
            {
                const auto& parameter = parameters.at (i);
                INFO (parameter.dump());
                CHECK (parameter.at ("id") == expected[i].id);
                CHECK (parameter.at ("unit") == expected[i].unit);
                CHECK (near (parameter.at ("minValue").get<double>(), expected[i].min));
                CHECK (near (parameter.at ("maxValue").get<double>(), expected[i].max));
                CHECK (near (parameter.at ("value").get<double>(), expected[i].defaultValue));
                CHECK_FALSE (parameter.at ("name").get<std::string>().empty());
                CHECK_FALSE (parameter.at ("text").get<std::string>().empty());
                REQUIRE (parameter.contains ("defaultNormalized"));
                CHECK (std::abs (parameter.at ("defaultNormalized").get<double>() -
                                 parameter.at ("normalized").get<double>()) < 1.0e-6);
            }

            // Every parameter takes its maximum and minimum plain value exactly; each change is one undo step.
            for (const auto& e : expected)
            {
                f.set (device, e.id, e.max);
                f.set (device, e.id, e.min);
            }
            // Exactly one undo step per change. (Setting a value equal to the current one records nothing: the
            // maximum is a change unless it is the default, e.g. reverb width 100 %; the minimum always is.)
            std::size_t changes = 0;
            for (const auto& e : expected)
                changes += juce::exactlyEqual (e.max, e.defaultValue) ? 1u : 2u;
            for (std::size_t undone = 0; undone < changes; ++undone)
            {
                INFO ("undo step " << undone + 1 << " of " << changes);
                REQUIRE (call (f.dispatcher, "edit.getHistory").at ("undoDescription") == "device.setParameter");
                CHECK (call (f.dispatcher, "edit.undo").at ("applied") == true);
            }
            pumpMessageLoop();
            const auto restored = f.parameters (device);
            for (std::size_t i = 0; i < expected.size(); ++i)
            {
                INFO (restored.at (i).dump());
                CHECK (near (restored.at (i).at ("value").get<double>(), expected[i].defaultValue));
            }
            CHECK (call (f.dispatcher, "edit.getHistory").at ("undoDescription") == "device.addEffect");
        }
    }
}

TEST_CASE ("T-046 built-in effect parameters: display texts, the filter mode is discrete, out-of-range fails",
           "[devices][effects][parameters]")
{
    Fixture f;
    const auto filter = f.addEffect ("filter");
    auto mode = f.parameters (filter).at (0);
    CHECK (mode.at ("steps") == 2);
    CHECK (mode.at ("text") == "Low-pass");
    mode = f.set (filter, "mode", 1);
    CHECK (mode.at ("text") == "High-pass");
    CHECK (mode.at ("normalized") == 1.0);
    CHECK (f.set (filter, "cutoff", 440).at ("text") == "440.0 Hz");

    const auto compressor = f.addEffect ("compressor");
    CHECK (f.set (compressor, "threshold", -20).at ("text") == "-20.0 dB");
    CHECK (f.set (compressor, "attack", 1).at ("text") == "1.00 ms");

    const auto eq = f.addEffect ("eq");
    CHECK (f.set (eq, "lowShelfGain", 6).at ("text") == "+6.00 dB");
    CHECK (f.set (eq, "lowShelfFreq", 100).at ("text") == "100 Hz");

    const auto result = f.dispatcher.dispatch ("device.setParameter",
                                               {{"deviceId", compressor}, {"parameterId", "ratio"}, {"value", 40}});
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == vibe::commands::ErrorCode::invalidParams);
}

TEST_CASE ("T-046 AC1 golden: EQ with fixed parameters", "[devices][effects][golden]")
{
    goldenTest ("eq",
                {{"lowShelfFreq", 200},
                 {"lowShelfGain", 6},
                 {"mid1Freq", 880},
                 {"mid1Gain", -12},
                 {"mid1Q", 2},
                 {"highShelfFreq", 4000},
                 {"highShelfGain", 3}},
                1, "effect-eq-mono-16bit.wav");
}

TEST_CASE ("T-046 AC1 golden: compressor with fixed parameters", "[devices][effects][golden]")
{
    goldenTest ("compressor", {{"threshold", -24}, {"ratio", 6}, {"attack", 2}, {"release", 50}, {"makeup", 6}}, 1,
                "effect-compressor-mono-16bit.wav");
}

TEST_CASE ("T-046 AC1 golden: reverb with fixed parameters", "[devices][effects][golden]")
{
    goldenTest ("reverb", {{"size", 60}, {"damping", 40}, {"width", 100}, {"mix", 40}}, 2,
                "effect-reverb-stereo-16bit.wav");
}

TEST_CASE ("T-046 AC1 golden: delay with fixed parameters", "[devices][effects][golden]")
{
    goldenTest ("delay", {{"time", 100}, {"feedback", 50}, {"mix", 50}}, 1, "effect-delay-mono-16bit.wav");
}

TEST_CASE ("T-046 AC1 golden: chorus with fixed parameters", "[devices][effects][golden]")
{
    goldenTest ("chorus", {{"rate", 2}, {"depth", 5}, {"mix", 50}}, 2, "effect-chorus-stereo-16bit.wav");
}

TEST_CASE ("T-046 AC1 golden: low-pass and high-pass filter with fixed parameters", "[devices][effects][golden]")
{
    goldenTest ("filter", {{"mode", 0}, {"cutoff", 500}, {"resonance", 2}}, 1, "effect-filter-lowpass-mono-16bit.wav");
    goldenTest ("filter", {{"mode", 1}, {"cutoff", 2000}, {"resonance", 0.707}}, 1,
                "effect-filter-highpass-mono-16bit.wav");
}

TEST_CASE ("T-046 AC2 EQ low-shelf +6 dB at 100 Hz raises a 50 Hz sine by 6 +/- 0.5 dB and a 5 kHz sine by < 0.5 dB",
           "[devices][effects][eq]")
{
    // Steady-state peak over the last 0.5 s of a 1 s sine at 0.25, with and without the EQ.
    const auto change = [] (double frequency)
    {
        Fixture f;
        f.importClip (sine (1.0, frequency, 0.25f), "sine");
        const auto dry = peakBetween (f.render (1.0, "dry"), 0.5, 1.0);
        const auto eq = f.addEffect ("eq");
        f.set (eq, "lowShelfFreq", 100);
        f.set (eq, "lowShelfGain", 6); // lowShelfQ stays at its default (1/sqrt 2)
        const auto wet = peakBetween (f.render (1.0, "eq"), 0.5, 1.0);
        REQUIRE (dry > 0.2);
        return toDb (wet / dry);
    };

    const auto low = change (50.0);
    INFO ("50 Hz: " << low << " dB");
    CHECK (std::abs (low - 6.0) <= 0.5);
    const auto high = change (5000.0);
    INFO ("5 kHz: " << high << " dB");
    CHECK (std::abs (high) < 0.5);
}

TEST_CASE ("T-046 AC3 compressor -20 dB 4:1 attack 1 ms release 100 ms: a 0 dBFS 1 kHz sine settles at -15 +/- 1.5 "
           "dBFS; a -30 dBFS sine changes by < 0.5 dB",
           "[devices][effects][compressor]")
{
    const auto render = [] (float amplitude, bool compressed)
    {
        Fixture f;
        f.importClip (sine (2.0, 1000.0, amplitude), "sine");
        if (compressed)
        {
            const auto compressor = f.addEffect ("compressor");
            f.set (compressor, "threshold", -20);
            f.set (compressor, "ratio", 4);
            f.set (compressor, "attack", 1);
            f.set (compressor, "release", 100);
            f.set (compressor, "makeup", 0);
        }
        return peakBetween (f.render (2.0, compressed ? "compressed" : "dry"), 1.5, 2.0);
    };

    const auto dryLoud = render (1.0f, false);
    INFO ("dry 0 dBFS sine: " << toDb (dryLoud) << " dBFS");
    REQUIRE (std::abs (toDb (dryLoud)) < 0.01);
    const auto loud = toDb (render (1.0f, true));
    INFO ("compressed 0 dBFS sine: " << loud << " dBFS");
    CHECK (std::abs (loud - -15.0) <= 1.5);

    const auto quietAmplitude = static_cast<float> (juce::Decibels::decibelsToGain (-30.0));
    const auto quietChange = toDb (render (quietAmplitude, true) / render (quietAmplitude, false));
    INFO ("-30 dBFS sine changes by " << quietChange << " dB");
    CHECK (std::abs (quietChange) < 0.5);
}

TEST_CASE ("T-046 built-in effect parameters survive project.save and project.open; the render matches",
           "[devices][effects][project]")
{
    Fixture f;
    f.importClip (goldenInput(), "input");
    const auto delay = f.addEffect ("delay");
    const auto eq = f.addEffect ("eq");
    f.set (delay, "time", 50);
    f.set (eq, "lowShelfGain", -6);
    const auto delayParameters = f.parameters (delay);
    const auto eqParameters = f.parameters (eq);
    const auto before = f.render (0.3, "before");

    vibe::test::TempDir dir;
    const auto path = dir.file ("effects.vibe").getFullPathName().toStdString();
    call (f.dispatcher, "project.save", {{"path", path}});
    call (f.dispatcher, "project.open", {{"path", path}});
    pumpMessageLoop();
    CHECK (f.parameters (delay) == delayParameters);
    CHECK (f.parameters (eq) == eqParameters);
    const auto after = f.render (0.3, "after");
    float difference = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < before.getNumSamples(); ++i)
            difference = std::max (difference, std::abs (before.getSample (ch, i) - after.getSample (ch, i)));
    CHECK (difference < 1.0e-6f);
}

TEST_CASE ("T-046 a bypassed built-in effect passes audio through unchanged", "[devices][effects]")
{
    Fixture f;
    f.importClip (goldenInput(), "input");
    const auto dry = f.render (0.2, "dry");
    const auto reverb = f.addEffect ("reverb");
    call (f.dispatcher, "device.setBypass", {{"deviceId", reverb}, {"bypassed", true}});
    const auto bypassed = f.render (0.2, "bypassed");
    float difference = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < dry.getNumSamples(); ++i)
            difference = std::max (difference, std::abs (dry.getSample (ch, i) - bypassed.getSample (ch, i)));
    CHECK (difference < 1.0e-6f);
}

TEST_CASE ("T-046 delay at 2000 ms renders at 44.1 kHz: the echo is exactly 88200 samples after the impulse",
           "[devices][effects][delay]")
{
    constexpr double rate = 44100.0;
    constexpr int impulseAt = 441; // 10 ms
    Fixture f;
    juce::AudioBuffer<float> impulse (1, static_cast<int> (0.1 * rate));
    impulse.clear();
    impulse.setSample (0, impulseAt, 0.8f);
    f.importClip (impulse, "impulse", rate);
    const auto delay = f.addEffect ("delay");
    f.set (delay, "time", 2000);
    f.set (delay, "feedback", 0);
    f.set (delay, "mix", 50);
    const auto rendered = f.render (2.2, "delay-2000ms-44k", rate);
    REQUIRE (rendered.getNumSamples() >= static_cast<int> (2.1 * rate));

    const auto echoSamples = static_cast<int> (2.0 * rate); // 88200
    for (int ch = 0; ch < 2; ++ch)
    {
        const auto* data = rendered.getReadPointer (ch);
        const auto peakIn = [&] (int from, int to)
        {
            return static_cast<int> (std::max_element (data + from, data + to,
                                                       [] (float a, float b) { return std::abs (a) < std::abs (b); }) -
                                     data);
        };
        const auto dry = peakIn (0, static_cast<int> (rate));
        const auto echo = peakIn (static_cast<int> (rate), rendered.getNumSamples());
        INFO ("channel " << ch << ": dry peak at " << dry << " (" << data[dry] << "), echo at " << echo << " ("
                         << data[echo] << ")");
        CHECK (dry == impulseAt);
        CHECK (echo - dry == echoSamples);
        CHECK (data[dry] > 0.1f);
        CHECK (std::abs (data[echo] - data[dry]) < 1.0e-4f); // mix 50 %: dry and wet gains equal
        for (int i = 0; i < rendered.getNumSamples(); ++i)
            if (i != dry && i != echo)
                REQUIRE (std::abs (data[i]) < 1.0e-6f); // nothing else: no read outside the line
    }
}

namespace
{
/**
    Drives a built-in effect directly (not inserted in a chain, so the playback graph never touches it): stereo
    blocks of 480 samples at 48 kHz of a 1 kHz cosine, amplitude `amplitude`. A block is exactly 10 periods, so each
    block starts at a cosine peak: a parameter change that applied instantly would jump right there.
*/
struct DirectEffect
{
    static constexpr int blockSize = 480;

    DirectEffect (Fixture& f, const char* type, float amplitudeToUse)
        : amplitude (amplitudeToUse)
    {
        plugin = f.dispatcher.context().project()->edit().getPluginCache().createNewPlugin (type, {});
        effect = dynamic_cast<vibe::audio::BuiltinEffectPlugin*> (plugin.get());
        REQUIRE (effect != nullptr);
    }

    void set (std::size_t parameter, float value)
    {
        effect->parameter (parameter).setParameter (value, juce::dontSendNotification);
        REQUIRE (juce::exactlyEqual (effect->value (parameter), value));
    }

    void initialise() { plugin->initialise ({tracktion::TimePosition(), renderRate, blockSize}); }

    /** Processes `blocks` blocks; returns the largest step between consecutive output samples (both channels),
        including the step from the last sample of the previous call. */
    float process (int blocks)
    {
        float largestStep = 0.0f;
        juce::AudioBuffer<float> buffer (2, blockSize);
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const auto t = static_cast<double> (sample++) / renderRate;
                const auto x =
                    static_cast<float> (amplitude * std::cos (juce::MathConstants<double>::twoPi * 1000.0 * t));
                buffer.setSample (0, i, x);
                buffer.setSample (1, i, x);
            }
            const tracktion::PluginRenderContext context (&buffer, juce::AudioChannelSet::stereo(), 0, blockSize,
                                                          nullptr, 0.0, tracktion::TimeRange(), false, false, true,
                                                          false);
            plugin->applyToBuffer (context);
            for (int ch = 0; ch < 2; ++ch)
            {
                for (int i = 0; i < blockSize; ++i)
                {
                    const auto y = buffer.getSample (ch, i);
                    if (hasPrevious)
                        largestStep = std::max (largestStep, std::abs (y - previous[static_cast<std::size_t> (ch)]));
                    previous[static_cast<std::size_t> (ch)] = y;
                }
            }
            hasPrevious = true;
        }
        return largestStep;
    }

    float amplitude;
    tracktion::Plugin::Ptr plugin;
    vibe::audio::BuiltinEffectPlugin* effect = nullptr;
    std::int64_t sample = 0;
    std::array<float, 2> previous{};
    bool hasPrevious = false;
};

/** Runs `effect` to a steady state, changes `parameter` to `value`, and checks that while the change takes effect
    the output has no step larger than in the steady states before and after (plus 50 %): the change ramps
    instead of jumping. `transitionBlocks` covers the ramp (and, for feedback, one delay time); `settleBlocks` lets
    the new steady state build up (feedback repeats). */
void checkSmoothChange (DirectEffect& effect, std::size_t parameter, float value, int transitionBlocks = 10,
                        int settleBlocks = 20)
{
    effect.initialise();
    effect.process (20); // fill delay lines, settle
    const auto steadyBefore = effect.process (10);
    effect.set (parameter, value);
    const auto transition = effect.process (transitionBlocks);
    effect.process (settleBlocks);
    const auto steadyAfter = effect.process (10);
    INFO ("largest step: steady before " << steadyBefore << ", during the change " << transition << ", steady after "
                                         << steadyAfter);
    REQUIRE (steadyBefore > 0.0f);
    CHECK (transition <= 1.5f * std::max (steadyBefore, steadyAfter));
}
} // namespace

TEST_CASE ("T-046 delay time and mix changes ramp: no click", "[devices][effects][delay][smoothing]")
{
    using Delay = vibe::audio::BuiltinDelayPlugin;
    SECTION ("time 100 -> 100.5 ms (half a period: an instant change would flip the echo's sign)")
    {
        Fixture f;
        DirectEffect delay (f, Delay::xmlTypeName, 0.5f);
        delay.set (Delay::time, 100.0f);
        delay.set (Delay::feedback, 0.0f);
        delay.set (Delay::mix, 100.0f);
        checkSmoothChange (delay, Delay::time, 100.5f);
    }
    SECTION ("mix 0 -> 100 % with the echo in opposite phase")
    {
        Fixture f;
        DirectEffect delay (f, Delay::xmlTypeName, 0.5f);
        delay.set (Delay::time, 100.5f);
        delay.set (Delay::feedback, 0.0f);
        delay.set (Delay::mix, 0.0f);
        checkSmoothChange (delay, Delay::mix, 100.0f);
    }
    SECTION ("feedback 0 -> 50 % with the echo in opposite phase")
    {
        Fixture f;
        DirectEffect delay (f, Delay::xmlTypeName, 0.5f);
        delay.set (Delay::time, 100.5f);
        delay.set (Delay::feedback, 0.0f);
        delay.set (Delay::mix, 100.0f);
        // The feedback reaches the output one delay time (4824 samples) later; it must fade in, not jump. The
        // repeats halve every 100 ms: 1 s settles them (an instant change would step by about 0.25).
        checkSmoothChange (delay, Delay::feedback, 50.0f, 15, 100);
    }
}

TEST_CASE ("T-046 compressor makeup changes ramp: no click", "[devices][effects][compressor][smoothing]")
{
    using Compressor = vibe::audio::BuiltinCompressorPlugin;
    Fixture f;
    DirectEffect compressor (f, Compressor::xmlTypeName, 0.05f); // -26 dBFS: below the -20 dB threshold
    compressor.set (Compressor::makeup, 0.0f);
    checkSmoothChange (compressor, Compressor::makeup, 12.0f);
}

TEST_CASE ("T-046 chorus depth and mix changes ramp: no click", "[devices][effects][chorus][smoothing]")
{
    using Chorus = vibe::audio::BuiltinChorusPlugin;
    SECTION ("depth 0 -> 1 ms (the left delay moves by about half a period)")
    {
        Fixture f;
        DirectEffect chorus (f, Chorus::xmlTypeName, 0.5f);
        chorus.set (Chorus::rate, 0.05f);
        chorus.set (Chorus::depth, 0.0f);
        chorus.set (Chorus::mix, 100.0f);
        checkSmoothChange (chorus, Chorus::depth, 1.0f);
    }
    SECTION ("mix 0 -> 100 % with the delayed signal in about opposite phase")
    {
        Fixture f;
        DirectEffect chorus (f, Chorus::xmlTypeName, 0.5f);
        chorus.set (Chorus::rate, 0.05f);
        chorus.set (Chorus::depth, 1.0f);
        chorus.set (Chorus::mix, 0.0f);
        checkSmoothChange (chorus, Chorus::mix, 100.0f);
    }
}
