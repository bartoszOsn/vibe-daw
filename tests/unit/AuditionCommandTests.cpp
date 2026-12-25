// T-065: analysis.audition (plugin and preset audition): a plugin alone in a temporary edit, instruments playing the
// built-in reference phrase (or given notes), effects processing the built-in reference signal; analysis.analyze-style
// results.
// AC1: VibeTestSynth gives non-silent stats, strongest band where the phrase's fundamentals are.
// AC2: VibeTestGain at -12 dB is 12 +- 0.2 LU below the reference signal.
// AC3: two presets of VibeTestSynth give different descriptions and stats.
// AC4: project.get and the undo history are unchanged after an audition.
// Also: the reference signal, built-in devices, custom phrases, errors, no project needed.

#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisDescription.h"
#include "vibe/analysis/Audition.h"
#include "vibe/analysis/LevelStats.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

using Catch::Matchers::WithinAbs;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump().substr (0, 4000));
    REQUIRE (result.ok());
    pumpMessageLoop (5);
    return result.value();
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

/** The test VST3 plugins scanned, a temporary folder as the only VST3 preset root; no project open. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::test::TempDir presetRoot;
    std::string testSynth;
    std::string testGain;

    Fixture()
    {
        const juce::File engineExe (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        REQUIRE (engineExe.existsAsFile());
        dispatcher.context().pluginScanner().workerExecutable = engineExe;
        dispatcher.context().vst3PresetRoots() = {presetRoot.path()};
        const auto scanned = call (dispatcher, "plugins.scan",
                                   {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
        INFO (scanned.dump());
        REQUIRE (scanned.at ("failed") == json::array());
        testSynth = catalogueId (dispatcher, "VibeTestSynth");
        testGain = catalogueId (dispatcher, "VibeTestGain");
    }

    vibe::schema::AnalysisAuditionResult audition (const json& params)
    {
        const auto response = dispatcher.dispatch ("analysis.audition", params);
        INFO (params.dump() << " -> " << response.toJson().dump().substr (0, 4000));
        REQUIRE (response.ok());
        pumpMessageLoop (5);
        return response.value().get<vibe::schema::AnalysisAuditionResult>();
    }

    void requireInvalidParams (const json& params, const std::string& path)
    {
        const auto response = dispatcher.dispatch ("analysis.audition", params);
        INFO (params.dump() << " -> " << response.toJson().dump());
        REQUIRE_FALSE (response.ok());
        CHECK (response.error().code == ErrorCode::invalidParams);
        CHECK (response.error().data.at ("path").get<std::string>() == path);
    }
};

double noteFrequency (std::int64_t pitch)
{
    return 440.0 * std::pow (2.0, (static_cast<double> (pitch) - 69.0) / 12.0);
}

/** Index in spectralBands of the band holding `frequency`. */
std::size_t bandOf (double frequency)
{
    for (std::size_t i = 0; i < vibe::analysis::spectralBands.size(); ++i)
        if (frequency >= vibe::analysis::spectralBands[i].lowHz && frequency < vibe::analysis::spectralBands[i].highHz)
            return i;
    FAIL ("frequency " << frequency << " is outside the bands");
    return 0;
}

std::size_t strongestBand (const vibe::schema::AnalysisSpectrum& spectrum)
{
    const auto it = std::max_element (spectrum.bands.begin(), spectrum.bands.end(),
                                      [] (const auto& a, const auto& b) { return a.powerDb < b.powerDb; });
    return static_cast<std::size_t> (std::distance (spectrum.bands.begin(), it));
}

/** Energy per band of a phrase on VibeTestSynth (pure sines, amplitude gain * velocity / 127): sum of a^2 / 2 times
    the note's duration, by the band of the note's fundamental. */
std::array<double, vibe::analysis::spectralBands.size()>
expectedBandEnergy (const std::vector<vibe::schema::NoteInput>& notes, double gain)
{
    std::array<double, vibe::analysis::spectralBands.size()> energy{};
    for (const auto& note : notes)
    {
        const auto amplitude = gain * static_cast<double> (note.velocity.value_or (100)) / 127.0;
        energy[bandOf (noteFrequency (note.pitch))] +=
            amplitude * amplitude / 2.0 * vibe::analysis::AuditionEdit::beatsToSeconds (note.length);
    }
    return energy;
}

json parameterNamed (const vibe::schema::AnalysisAuditionResult& result, const std::string& name)
{
    for (const auto& parameter : result.parameters)
        if (parameter.name == name)
            return json (parameter);
    FAIL ("no parameter " << name);
    return {};
}
} // namespace

TEST_CASE ("T-065 analysis.audition is a query that needs no project", "[analysis][audition][commands]")
{
    Fixture fixture;
    CHECK_FALSE (fixture.dispatcher.isMutating ("analysis.audition"));
    const auto result = fixture.audition ({{"pluginId", "synth"}});
    CHECK (fixture.dispatcher.context().project() == nullptr); // no project was opened or created
    CHECK (result.category == vibe::schema::PluginCategory::instrument);
    CHECK (result.pluginId == "synth");
    CHECK_FALSE (result.reference.has_value());
    REQUIRE_FALSE (result.presets.empty()); // the synth's factory presets (T-128)
    CHECK (result.presets.front().name == "Init");
    CHECK_FALSE (result.parameters.empty());
    CHECK (result.sampleRate == 48000);
    // The reference phrase ends at beat 8 (4 s at 120 BPM), plus the 2 s tail.
    CHECK_THAT (result.durationSeconds, WithinAbs (6.0, 1e-9));
    CHECK (result.levels.samplePeakDb > -40.0);
    CHECK (result.description.starts_with ("Integrated loudness "));
}

TEST_CASE (
    "T-065 AC1 auditioning VibeTestSynth is non-silent with its strongest band where the phrase's fundamentals are",
    "[analysis][audition][commands]")
{
    Fixture fixture;
    const auto result = fixture.audition ({{"pluginId", fixture.testSynth}});
    INFO (result.description);
    CHECK (result.category == vibe::schema::PluginCategory::instrument);

    // Non-silent stats.
    CHECK (result.levels.samplePeakDb > -20.0);
    CHECK (result.levels.integratedLufs > -40.0);
    CHECK (result.spectrum.totalPowerDb > -40.0);
    CHECK_FALSE (result.description.starts_with ("Silent"));

    // The phrase's fundamentals: the band they put the most energy into is the strongest band of the result.
    const auto& phrase = vibe::analysis::auditionReferencePhrase();
    const auto expected = expectedBandEnergy (phrase, 0.5); // "Default" program: gain 0.5
    const auto expectedBand = static_cast<std::size_t> (
        std::distance (expected.begin(), std::max_element (expected.begin(), expected.end())));
    auto sorted = expected;
    std::sort (sorted.begin(), sorted.end(), std::greater<>());
    REQUIRE (10.0 * std::log10 (sorted[0] / sorted[1]) > 1.0); // the phrase has a clear strongest band
    CHECK (strongestBand (result.spectrum) == expectedBand);
    CHECK (vibe::schema::toString (result.spectrum.bands[expectedBand].name) == "lowMid");

    // Bands holding fundamentals carry real energy; bands that neither hold one nor border one are far below (pure
    // sines: only window leakage and note edges reach them; C2 at 65 Hz leaks into the neighbouring sub band).
    std::set<std::size_t> fundamentals;
    for (const auto& note : phrase)
        fundamentals.insert (bandOf (noteFrequency (note.pitch)));
    for (std::size_t i = 0; i < result.spectrum.bands.size(); ++i)
    {
        INFO ("band " << vibe::analysis::spectralBands[i].name);
        const bool borders = fundamentals.count (i - 1) > 0 || fundamentals.count (i + 1) > 0;
        if (fundamentals.count (i) > 0)
            CHECK (result.spectrum.bands[i].relativeDb > -20.0);
        else if (!borders)
            CHECK (result.spectrum.bands[i].relativeDb < -40.0);
    }

    // Given notes replace the reference phrase: one A2 (110 Hz, bass band) for 2 beats.
    const auto bass = fixture.audition (
        {{"pluginId", fixture.testSynth},
         {"phrase", json::array ({{{"pitch", 45}, {"start", 0}, {"length", 2}, {"velocity", 127}}})}});
    CHECK (vibe::schema::toString (bass.spectrum.bands[strongestBand (bass.spectrum)].name) == "bass");
    CHECK_THAT (bass.durationSeconds, WithinAbs (3.0, 1e-9)); // 1 s of notes + 2 s tail
    // An A5 (880 Hz) lands in the mid band.
    const auto high = fixture.audition (
        {{"pluginId", fixture.testSynth}, {"phrase", json::array ({{{"pitch", 81}, {"start", 0.5}, {"length", 1}}})}});
    CHECK (vibe::schema::toString (high.spectrum.bands[strongestBand (high.spectrum)].name) == "mid");
}

TEST_CASE ("T-173 a muted note does not sound in an audition", "[analysis][audition][commands]")
{
    Fixture fixture;
    const auto listen = [&fixture] (bool muted)
    {
        const json low{{"pitch", 45}, {"start", 0}, {"length", 2}, {"velocity", 40}};
        const json high{{"pitch", 81}, {"start", 0}, {"length", 2}, {"velocity", 127}, {"muted", muted}};
        return fixture.audition ({{"pluginId", fixture.testSynth}, {"phrase", json::array ({low, high})}});
    };
    const auto mid = bandOf (noteFrequency (81));
    // Unmuted the A5 is the loudest; muted only the A2 is left.
    CHECK (strongestBand (listen (false).spectrum) == mid);
    const auto muted = listen (true);
    CHECK (strongestBand (muted.spectrum) == bandOf (noteFrequency (45)));
    CHECK (muted.spectrum.bands[mid].relativeDb < -40.0);
}

TEST_CASE ("T-065 AC2 auditioning VibeTestGain at -12 dB is 12 +- 0.2 LU below the reference signal",
           "[analysis][audition][commands]")
{
    Fixture fixture;

    // The parameter ids come with every audition result (no device needed to discover them).
    const auto unity = fixture.audition ({{"pluginId", fixture.testGain}});
    CHECK (unity.category == vibe::schema::PluginCategory::effect);
    REQUIRE (unity.reference.has_value());
    const auto gainId = parameterNamed (unity, "Gain").at ("id").get<std::string>();
    CHECK_THAT (unity.durationSeconds, WithinAbs (6.0, 1e-9)); // 4 s signal + 2 s tail
    // At 0 dB the effect passes the reference signal unchanged (the audition path itself is unity gain).
    CHECK_THAT (unity.levels.integratedLufs - unity.reference->levels.integratedLufs, WithinAbs (0.0, 0.05));

    const auto quiet = fixture.audition (
        {{"pluginId", fixture.testGain}, {"parameters", json::array ({{{"parameterId", gainId}, {"value", -12}}})}});
    REQUIRE (quiet.reference.has_value());
    CHECK_THAT (parameterNamed (quiet, "Gain").at ("value").get<double>(), WithinAbs (-12.0, 1e-3));
    INFO ("output " << quiet.levels.integratedLufs << " LUFS, reference " << quiet.reference->levels.integratedLufs);
    CHECK_THAT (quiet.levels.integratedLufs - quiet.reference->levels.integratedLufs, WithinAbs (-12.0, 0.2));

    // `reference` is the built-in reference signal itself (padded with the silent tail), measured independently.
    const auto signal = vibe::analysis::auditionReferenceSignal (48000.0);
    juce::AudioBuffer<float> padded (2, 6 * 48000);
    padded.clear();
    for (int ch = 0; ch < 2; ++ch)
        padded.copyFrom (ch, 0, signal, ch, 0, signal.getNumSamples());
    const auto direct = vibe::analysis::measureLevels (padded, 48000.0);
    CHECK_THAT (quiet.reference->levels.integratedLufs, WithinAbs (direct.integratedLufs, 1e-9));
    CHECK_THAT (quiet.levels.integratedLufs - direct.integratedLufs, WithinAbs (-12.0, 0.2));
    // The reference and its description are the same for every effect audition.
    CHECK (quiet.reference->description == unity.reference->description);
}

TEST_CASE ("T-065 AC3 two presets of VibeTestSynth give different descriptions and stats",
           "[analysis][audition][commands]")
{
    Fixture fixture;
    const auto first = fixture.audition ({{"pluginId", fixture.testSynth}, {"presetId", "program:0"}});
    const auto second = fixture.audition ({{"pluginId", fixture.testSynth}, {"presetId", "program:1"}});

    REQUIRE (first.preset.has_value());
    REQUIRE (second.preset.has_value());
    CHECK (first.preset->name == "Default");
    CHECK (second.preset->name == "Quiet");
    REQUIRE (first.presets.size() == 2);
    CHECK (first.presets == second.presets);
    CHECK (parameterNamed (first, "Gain").at ("normalized").get<double>() > 0.49);
    CHECK (parameterNamed (second, "Gain").at ("normalized").get<double>() < 0.13);

    INFO (first.description << "\n" << second.description);
    CHECK (first.description != second.description);
    // "Quiet" has a quarter of the gain of "Default": 12 dB lower.
    CHECK_THAT (first.levels.integratedLufs - second.levels.integratedLufs, WithinAbs (12.04, 0.2));
    CHECK_THAT (first.levels.samplePeakDb - second.levels.samplePeakDb, WithinAbs (12.04, 0.2));
    // Same notes, so the spectral shape is the same.
    CHECK (strongestBand (first.spectrum) == strongestBand (second.spectrum));
}

TEST_CASE ("T-065 AC4 project.get and the undo history are unchanged after auditions", "[analysis][audition][commands]")
{
    Fixture fixture;
    auto& dispatcher = fixture.dispatcher;
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Keys"}})
                           .at ("track")
                           .at ("id")
                           .get<std::string>();
    const auto synth = call (dispatcher, "device.addInstrument", {{"trackId", track}, {"pluginId", fixture.testSynth}})
                           .at ("device")
                           .at ("id")
                           .get<std::string>();
    call (dispatcher, "device.addEffect", {{"trackId", track}, {"pluginId", fixture.testGain}});
    const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 4}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    call (dispatcher, "notes.add", {{"clipId", clip}, {"notes", {{{"pitch", 60}, {"start", 0}, {"length", 1}}}}});
    call (dispatcher, "edit.undo"); // a redo step too
    call (dispatcher, "project.save",
          {{"path", fixture.testEngine.tempDir().file ("audition.vibe").getFullPathName().toStdString()}});

    const auto project = call (dispatcher, "project.get");
    const auto history = call (dispatcher, "edit.getHistory");
    const auto parameters = call (dispatcher, "device.listParameters", {{"deviceId", synth}});
    REQUIRE (project.at ("dirty") == false);

    // The same plugins as in the project, with a preset and parameters; an instrument with notes; a failing one.
    fixture.audition ({{"pluginId", fixture.testSynth}, {"presetId", "program:1"}});
    const auto gainId = parameterNamed (fixture.audition ({{"pluginId", fixture.testGain}}), "Gain").at ("id");
    fixture.audition (
        {{"pluginId", fixture.testGain}, {"parameters", json::array ({{{"parameterId", gainId}, {"value", -30}}})}});
    fixture.audition (
        {{"pluginId", "synth"}, {"phrase", json::array ({{{"pitch", 50}, {"start", 0}, {"length", 1}}})}});
    fixture.audition ({{"pluginId", "reverb"}});
    fixture.requireInvalidParams ({{"pluginId", fixture.testSynth}, {"presetId", "program:9"}}, "params.presetId");
    pumpMessageLoop (50);

    CHECK (call (dispatcher, "project.get") == project);
    CHECK (call (dispatcher, "edit.getHistory") == history);
    CHECK (call (dispatcher, "device.listParameters", {{"deviceId", synth}}) == parameters);

    // Undo/redo still work on the project's own history.
    call (dispatcher, "edit.redo");
    CHECK (call (dispatcher, "notes.list", {{"clipId", clip}}).at ("notes").size() == 1);
}

TEST_CASE ("T-065 built-in effects process the reference signal", "[analysis][audition][commands]")
{
    Fixture fixture;
    const auto reverb = fixture.audition ({{"pluginId", "reverb"}});
    REQUIRE (reverb.reference.has_value());
    CHECK (reverb.category == vibe::schema::PluginCategory::effect);
    CHECK (reverb.levels.samplePeakDb > -40.0);
    // The reverb adds a tail and changes the sound: the statistics differ from the dry signal.
    CHECK (std::abs (reverb.levels.integratedLufs - reverb.reference->levels.integratedLufs) > 0.1);

    // The low-pass filter at 200 Hz removes most energy above 2 kHz.
    const auto filter = fixture.audition (
        {{"pluginId", "filter"},
         {"parameters",
          json::array ({{{"parameterId", "mode"}, {"normalized", 0}}, {{"parameterId", "cutoff"}, {"value", 200}}})}});
    REQUIRE (filter.reference.has_value());
    const auto upper = [] (const vibe::schema::AnalysisSpectrum& spectrum) { return spectrum.bands[4].powerDb; };
    CHECK (upper (filter.spectrum) < upper (filter.reference->spectrum) - 12.0);
}

TEST_CASE ("T-065 the reference signal is deterministic, stereo, 4 s and below -1 dBFS", "[analysis][audition]")
{
    const auto a = vibe::analysis::auditionReferenceSignal (48000.0);
    const auto b = vibe::analysis::auditionReferenceSignal (48000.0);
    REQUIRE (a.getNumChannels() == 2);
    REQUIRE (a.getNumSamples() == 4 * 48000);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            REQUIRE (juce::exactlyEqual (a.getSample (ch, i), b.getSample (ch, i)));

    const auto levels = vibe::analysis::measureLevels (a, 48000.0);
    CHECK (levels.truePeakDb < -1.0);
    CHECK (levels.samplePeakDb > -12.0);
    CHECK (levels.integratedLufs > -30.0);
    CHECK (levels.correlation < 0.99); // independent pink noise per channel
    CHECK (levels.correlation > 0.5);
    CHECK (levels.crestFactorDb > 10.0); // transients

    // Energy across the spectrum: kick and chord low, noise bursts and pink noise up to the top.
    const auto spectrum = vibe::analysis::measureSpectrum (a, 48000.0);
    for (const auto& band : spectrum.bands)
    {
        INFO ("band " << band.name);
        CHECK (band.relativeDb > -40.0);
    }
}

TEST_CASE ("T-065 invalid audition params return invalid_params with the path", "[analysis][audition][commands]")
{
    Fixture fixture;
    fixture.requireInvalidParams ({{"pluginId", "nope"}}, "params.pluginId");
    fixture.requireInvalidParams (
        {{"pluginId", "reverb"}, {"phrase", json::array ({{{"pitch", 60}, {"start", 0}, {"length", 1}}})}},
        "params.phrase");
    fixture.requireInvalidParams ({{"pluginId", "synth"}, {"phrase", json::array()}}, "params.phrase");
    fixture.requireInvalidParams (
        {{"pluginId", "synth"}, {"phrase", json::array ({{{"pitch", 60}, {"start", 0}, {"length", 0}}})}},
        "params.phrase[0].length");
    fixture.requireInvalidParams ({{"pluginId", "synth"},
                                   {"phrase", json::array ({{{"pitch", 60}, {"start", 0}, {"length", 1}},
                                                            {{"pitch", 60}, {"start", 63.5}, {"length", 1}}})}},
                                  "params.phrase[1]");
    fixture.requireInvalidParams ({{"pluginId", "sampler"}, {"presetId", "program:0"}}, "params.presetId");
    fixture.requireInvalidParams ({{"pluginId", "synth"}, {"presetId", "program:99"}}, "params.presetId");
    fixture.requireInvalidParams ({{"pluginId", fixture.testSynth}, {"presetId", "bogus"}}, "params.presetId");
    fixture.requireInvalidParams (
        {{"pluginId", "synth"},
         {"parameters", json::array ({{{"parameterId", "level"}, {"value", -6}}, {{"parameterId", "x"}}})}},
        "params.parameters[1].parameterId");
    fixture.requireInvalidParams (
        {{"pluginId", "synth"}, {"parameters", json::array ({{{"parameterId", "level"}, {"value", 99}}})}},
        "params.parameters[0].value");
    fixture.requireInvalidParams ({{"pluginId", "synth"}, {"parameters", json::array ({{{"parameterId", "level"}}})}},
                                  "params.parameters[0].value");
    fixture.requireInvalidParams (
        {{"pluginId", "synth"}, {"parameters", json::array ({{{"parameterId", "level"}, {"normalized", 2}}})}},
        "params.parameters[0].normalized");
}

TEST_CASE ("T-066 analysis.audition draws a spectrogram of the plugin's output on request",
           "[analysis][audition][commands]")
{
    Fixture fixture;
    CHECK_FALSE (fixture.audition ({{"pluginId", "synth"}}).spectrogram.has_value()); // only when requested

    const auto response =
        fixture.dispatcher.dispatch ("analysis.audition", {{"pluginId", "synth"}, {"spectrogram", {{"base64", true}}}});
    INFO (response.toJson().dump().substr (0, 2000));
    REQUIRE (response.ok());
    const auto result = response.value().get<vibe::schema::AnalysisAuditionResult>();
    CHECK (json (result) == response.value()); // strict schema round trip
    REQUIRE (result.spectrogram.has_value());
    const auto& image = *result.spectrogram;
    CHECK (image.width == 1024); // default size, as analysis.analyze
    CHECK (image.height == 512);
    const juce::File png (juce::String::fromUTF8 (image.path.c_str()));
    CHECK (png.isAChildOf (fixture.dispatcher.context().analysisOutputs().folder()));
    juce::MemoryBlock bytes;
    REQUIRE (png.loadFileAsData (bytes));
    static constexpr unsigned char signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    REQUIRE (bytes.getSize() > sizeof (signature));
    CHECK (std::memcmp (bytes.getData(), signature, sizeof (signature)) == 0);
    CHECK (image.byteSize == static_cast<std::int64_t> (bytes.getSize()));
    CHECK (image.byteSize <= 1000000);
    REQUIRE (image.base64.has_value());
    juce::MemoryOutputStream decoded;
    REQUIRE (juce::Base64::convertFromBase64 (decoded, juce::String (*image.base64)));
    CHECK (decoded.getMemoryBlock() == bytes);

    // Effects: the spectrogram shows the processed signal; custom sizes are accepted, bad sizes refused.
    const auto reverb = fixture.audition ({{"pluginId", "reverb"}, {"spectrogram", {{"width", 256}, {"height", 128}}}});
    REQUIRE (reverb.spectrogram.has_value());
    CHECK (reverb.spectrogram->width == 256);
    CHECK (reverb.spectrogram->height == 128);
    CHECK_FALSE (reverb.spectrogram->base64.has_value());
    fixture.requireInvalidParams ({{"pluginId", "synth"}, {"spectrogram", {{"width", 2048}}}},
                                  "params.spectrogram.width");
}
