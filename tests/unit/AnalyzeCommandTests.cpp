// T-063: analysis.analyze (the agent's "ears" as a command): loudness/level statistics (T-060), band energies with
// centroid and rolloff (T-061) and an optional spectrogram PNG (T-062) of the master or a set of tracks (T-059).
// AC1: result fields validate against the schema and match measureLevels / measureSpectrum of the same render.
// AC2: analysing a 4-bar project with 2 tracks finishes within 10 s.
// AC3: an unknown track id and an empty range return invalid_params.
// AC4 (RPC, no project.changed) is covered by tests/rpc/test_analysis.py.
// T-064: the result's `description` is describeAnalysis() of the same statistics; a silent range reads "Silent".
// Also: context before the range (ADR-061 edges), the engine-owned output folder and its retention, other
// invalid_params cases, and that the project and its undo history are not touched.

#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisDescription.h"
#include "vibe/analysis/AnalysisOutputs.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/LevelStats.h"
#include "vibe/analysis/Spectrogram.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <chrono>
#include <cmath>
#include <cstring>
#include <numbers>
#include <span>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double analysisRate = 48000.0;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    pumpMessageLoop (5);
    return result.value();
}

/** A new project with MIDI tracks "A" and "B", each with the built-in synth and one 4-bar (16-beat) clip with a
    chord pattern: A plays C3 on every beat, B plays a G4 note every other beat. 120 BPM, so the song is 8 s. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string a;
    std::string b;

    Fixture()
    {
        call (dispatcher, "project.new");
        a = addSynthTrack ("A", 48, 1.0);
        b = addSynthTrack ("B", 67, 2.0);
    }

    std::string addSynthTrack (const std::string& name, int pitch, double every)
    {
        const auto id = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", name}})
                            .at ("track")
                            .at ("id")
                            .get<std::string>();
        call (dispatcher, "device.addInstrument", {{"trackId", id}});
        const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", id}, {"start", 0}, {"length", 16}})
                              .at ("clip")
                              .at ("id")
                              .get<std::string>();
        json notes = json::array();
        for (double beat = 0.0; beat < 16.0; beat += every)
            notes.push_back ({{"pitch", pitch}, {"start", beat}, {"length", every * 0.5}, {"velocity", 100}});
        call (dispatcher, "notes.add", {{"clipId", clip}, {"notes", notes}});
        return id;
    }

    vibe::model::Project& project() { return *dispatcher.context().project(); }

    vibe::commands::CommandResult analyze (const json& params)
    {
        return dispatcher.dispatch ("analysis.analyze", params);
    }

    /** The render analysis.analyze makes for [start, end) beats (same window, same options). */
    vibe::analysis::AnalysisRenderResult referenceRender (const vibe::analysis::AnalysisTarget& target, double start,
                                                          double end, vibe::analysis::AnalysisWindow& window)
    {
        window = vibe::analysis::analysisWindow (project(), start, end, analysisRate);
        vibe::analysis::AnalysisRenderOptions options;
        options.sampleRate = analysisRate;
        options.scratchFolder = testEngine.tempDir().path();
        auto rendered = vibe::analysis::renderForAnalysis (project(), target, window.renderStartBeat,
                                                           window.renderEndBeat, options);
        pumpMessageLoop (5);
        INFO (rendered.message);
        REQUIRE (rendered.ok());
        REQUIRE (window.offset + window.length <= rendered.audio.getNumSamples());
        return rendered;
    }
};

std::vector<const float*> rangeOf (const juce::AudioBuffer<float>& audio, const vibe::analysis::AnalysisWindow& window)
{
    std::vector<const float*> pointers;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        pointers.push_back (audio.getReadPointer (ch) + window.offset);
    return pointers;
}

double powerDb (double power)
{
    return power > 0.0 ? std::max (-160.0, 10.0 * std::log10 (power)) : -160.0;
}

void requireInvalidParams (const vibe::commands::CommandResult& result, const std::string& path)
{
    INFO (result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::invalidParams);
    CHECK (result.error().data.at ("path").get<std::string>() == path);
}

/** Checks every statistic of `result` against measureLevels(context) / measureSpectrum() of the same render. */
void checkMatchesReference (const vibe::schema::AnalysisAnalyzeResult& result,
                            const vibe::analysis::AnalysisRenderResult& rendered,
                            const vibe::analysis::AnalysisWindow& window)
{
    using Catch::Matchers::WithinAbs;
    const auto range = rangeOf (rendered.audio, window);
    const auto levels = vibe::analysis::measureLevels (rendered.audio, analysisRate, window.offset, window.length);
    const auto plain = vibe::analysis::measureLevels (range, window.length, analysisRate);
    const auto spectrum = vibe::analysis::measureSpectrum (range, window.length, analysisRate);

    // The tolerance only absorbs floating-point summation differences; the same render gives the same numbers.
    constexpr double tol = 1e-9;
    const auto& got = result.levels;
    CHECK_THAT (got.integratedLufs, WithinAbs (levels.integratedLufs, tol));
    CHECK_THAT (got.maxShortTermLufs, WithinAbs (levels.maxShortTermLufs, tol));
    CHECK_THAT (got.maxMomentaryLufs, WithinAbs (levels.maxMomentaryLufs, tol));
    CHECK_THAT (got.loudnessRangeLu, WithinAbs (levels.loudnessRangeLu, tol));
    CHECK_THAT (got.samplePeakDb, WithinAbs (levels.samplePeakDb, tol));
    CHECK_THAT (got.truePeakDb, WithinAbs (levels.truePeakDb, tol));
    CHECK_THAT (got.crestFactorDb, WithinAbs (levels.crestFactorDb, tol));
    CHECK (got.clippedSamples == levels.clippedSamples);
    CHECK_THAT (got.correlation, WithinAbs (levels.correlation, tol));
    REQUIRE (got.channels.size() == 2);
    REQUIRE (levels.channels.size() == 2);
    for (std::size_t ch = 0; ch < 2; ++ch)
    {
        CHECK_THAT (got.channels[ch].samplePeakDb, WithinAbs (levels.channels[ch].samplePeakDb, tol));
        CHECK_THAT (got.channels[ch].truePeakDb, WithinAbs (levels.channels[ch].truePeakDb, tol));
        CHECK_THAT (got.channels[ch].rmsDb, WithinAbs (levels.channels[ch].rmsDb, tol));
    }

    // Everything but the true peak is measureLevels() of the range alone (T-060 values).
    CHECK_THAT (got.integratedLufs, WithinAbs (plain.integratedLufs, tol));
    CHECK_THAT (got.samplePeakDb, WithinAbs (plain.samplePeakDb, tol));
    CHECK_THAT (got.crestFactorDb, WithinAbs (plain.crestFactorDb, tol));
    CHECK_THAT (got.channels[0].rmsDb, WithinAbs (plain.channels[0].rmsDb, tol));
    CHECK (got.truePeakDb >= got.samplePeakDb);

    // Spectrum (T-061 values).
    REQUIRE (result.spectrum.bands.size() == vibe::analysis::spectralBands.size());
    for (std::size_t i = 0; i < spectrum.bands.size(); ++i)
    {
        const auto& band = result.spectrum.bands[i];
        INFO ("band " << spectrum.bands[i].name);
        CHECK (vibe::schema::toString (band.name) == spectrum.bands[i].name);
        CHECK (juce::exactlyEqual (band.lowHz, spectrum.bands[i].lowHz));
        CHECK (juce::exactlyEqual (band.highHz, spectrum.bands[i].highHz));
        CHECK_THAT (band.powerDb, WithinAbs (powerDb (spectrum.bands[i].power), tol));
        CHECK_THAT (band.relativeDb, WithinAbs (spectrum.bands[i].relativeDb, tol));
    }
    CHECK_THAT (result.spectrum.totalPowerDb, WithinAbs (powerDb (spectrum.totalPower), tol));
    CHECK_THAT (result.spectrum.centroidHz, WithinAbs (spectrum.centroidHz, 1e-6));
    CHECK_THAT (result.spectrum.rolloffHz, WithinAbs (spectrum.rolloffHz, 1e-6));

    // T-064: the description is describeAnalysis() of the same statistics.
    INFO (result.description);
    CHECK (result.description == vibe::analysis::describeAnalysis (levels, spectrum));
    CHECK (result.description.starts_with ("Integrated loudness "));
    CHECK (result.description.size() <= 600);
}

bool hasPngSignature (const juce::MemoryBlock& data)
{
    static constexpr unsigned char signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    return data.getSize() >= sizeof (signature) && std::memcmp (data.getData(), signature, sizeof (signature)) == 0;
}
} // namespace

TEST_CASE ("T-063 AC1 master result validates against the schema and matches T-060/T-061 values of the same render",
           "[analysis][commands]")
{
    Fixture fixture;
    const auto before = call (fixture.dispatcher, "project.get");

    const auto response = fixture.analyze ({{"spectrogram", {{"width", 256}, {"height", 128}, {"base64", true}}}});
    INFO (response.toJson().dump().substr (0, 2000));
    REQUIRE (response.ok());

    // Strict parse with the generated from_json (types, required fields, no unknown fields).
    const auto result = response.value().get<vibe::schema::AnalysisAnalyzeResult>();
    CHECK (json (result) == response.value());

    CHECK (result.target == vibe::schema::AnalysisTargetKind::master);
    CHECK_FALSE (result.trackIds.has_value());
    CHECK (juce::exactlyEqual (result.start, 0.0));
    CHECK (juce::exactlyEqual (result.end, 16.0)); // the song: 4 bars
    CHECK_THAT (result.durationSeconds, Catch::Matchers::WithinAbs (8.0, 1e-9));
    CHECK (result.sampleRate == 48000);
    CHECK (result.levels.integratedLufs > -40.0); // audible
    CHECK (result.levels.integratedLufs < 0.0);

    vibe::analysis::AnalysisWindow window;
    const auto rendered = fixture.referenceRender (vibe::analysis::AnalysisTarget::master(), 0.0, 16.0, window);
    CHECK (window.offset == 0);
    CHECK (window.length == 384000);
    checkMatchesReference (result, rendered, window);

    // Spectrogram: a PNG in the engine-owned folder, identical to renderSpectrogramPng of the same range.
    REQUIRE (result.spectrogram.has_value());
    const auto& image = *result.spectrogram;
    CHECK (image.width == 256);
    CHECK (image.height == 128);
    const juce::File png (juce::String::fromUTF8 (image.path.c_str()));
    CHECK (png.isAChildOf (fixture.dispatcher.context().analysisOutputs().folder()));
    juce::MemoryBlock bytes;
    REQUIRE (png.loadFileAsData (bytes));
    CHECK (hasPngSignature (bytes));
    CHECK (image.byteSize == static_cast<std::int64_t> (bytes.getSize()));
    REQUIRE (image.base64.has_value());
    juce::MemoryOutputStream decoded;
    REQUIRE (juce::Base64::convertFromBase64 (decoded, juce::String (*image.base64)));
    CHECK (decoded.getMemoryBlock() == bytes);

    vibe::analysis::SpectrogramOptions options;
    options.width = 256;
    options.height = 128;
    const auto range = rangeOf (rendered.audio, window);
    const auto expected = vibe::analysis::encodeSpectrogramPng (
        vibe::analysis::renderSpectrogram (range, window.length, analysisRate, options));
    CHECK (expected == bytes);

    // A query: the project and its undo history are unchanged.
    CHECK (call (fixture.dispatcher, "project.get") == before);
    CHECK_FALSE (fixture.dispatcher.isMutating ("analysis.analyze"));
}

TEST_CASE ("T-063 AC1 track set over a custom range matches T-060/T-061 values of the same render (with context)",
           "[analysis][commands]")
{
    Fixture fixture;
    const auto history = call (fixture.dispatcher, "edit.getHistory");

    // Duplicates are ignored; the range starts mid-song, so 2 s (4 beats at 120 BPM) of context precede it.
    const auto response = fixture.analyze (
        {{"target", "tracks"}, {"trackIds", {fixture.a, fixture.b, fixture.a}}, {"start", 6}, {"end", 13.5}});
    INFO (response.toJson().dump());
    REQUIRE (response.ok());
    const auto result = response.value().get<vibe::schema::AnalysisAnalyzeResult>();
    CHECK (result.target == vibe::schema::AnalysisTargetKind::tracks);
    CHECK (result.trackIds == std::vector<std::string>{fixture.a, fixture.b});
    CHECK (juce::exactlyEqual (result.start, 6.0));
    CHECK (juce::exactlyEqual (result.end, 13.5));
    CHECK_THAT (result.durationSeconds, Catch::Matchers::WithinAbs (3.75, 1e-9));
    CHECK_FALSE (result.spectrogram.has_value());

    vibe::analysis::AnalysisWindow window;
    const auto rendered =
        fixture.referenceRender (vibe::analysis::AnalysisTarget::tracks ({fixture.a, fixture.b}), 6.0, 13.5, window);
    CHECK (juce::exactlyEqual (window.renderStartBeat, 2.0));
    CHECK (window.offset == 96000); // 2 s of context
    CHECK (window.length == 180000);
    checkMatchesReference (result, rendered, window);

    // A single track differs from the set.
    const auto single =
        fixture.analyze ({{"target", "tracks"}, {"trackIds", {fixture.b}}, {"start", 6}, {"end", 13.5}});
    REQUIRE (single.ok());
    CHECK (single.value().at ("levels").at ("integratedLufs").get<double>() < result.levels.integratedLufs);

    CHECK (call (fixture.dispatcher, "edit.getHistory") == history);
}

TEST_CASE ("T-063 context before the range: an echo of a note played 1.3 s before is heard", "[analysis][commands]")
{
    Fixture fixture;
    // Track A plays C3 for half a beat on every beat. The built-in delay at 1300 ms (2.6 beats), 100 % wet and no
    // feedback outputs only the echo: during [5.85, 5.98) it is the echo of the note at beat 3 (held until 3.5). A
    // render that starts at the range start (Tracktion itself pre-rolls only about 0.25 s) has an empty delay line
    // there; analysis.analyze renders 2 s of context first.
    const auto delay = call (fixture.dispatcher, "device.addEffect", {{"trackId", fixture.a}, {"pluginId", "delay"}})
                           .at ("device")
                           .at ("id")
                           .get<std::string>();
    for (const auto& [parameter, value] :
         {std::pair{"time", 1300.0}, std::pair{"feedback", 0.0}, std::pair{"mix", 100.0}})
        call (fixture.dispatcher, "device.setParameter",
              {{"deviceId", delay}, {"parameterId", parameter}, {"value", value}});

    const auto response =
        fixture.analyze ({{"target", "tracks"}, {"trackIds", {fixture.a}}, {"start", 5.85}, {"end", 5.98}});
    INFO (response.toJson().dump());
    REQUIRE (response.ok());
    const auto contextPeak = response.value().at ("levels").at ("samplePeakDb").get<double>();

    vibe::analysis::AnalysisRenderOptions options;
    options.scratchFolder = fixture.testEngine.tempDir().path();
    const auto cold = vibe::analysis::renderForAnalysis (
        fixture.project(), vibe::analysis::AnalysisTarget::tracks ({fixture.a}), 5.85, 5.98, options);
    pumpMessageLoop (5);
    REQUIRE (cold.ok());
    const auto coldPeak = vibe::analysis::measureLevels (cold.audio, cold.sampleRate).samplePeakDb;
    INFO ("with context " << contextPeak << " dB, cold start " << coldPeak << " dB");
    CHECK (contextPeak > -40.0);
    CHECK (contextPeak > coldPeak + 20.0);
}

TEST_CASE ("T-063 ADR-061 range true peak uses the audio around the range instead of silence", "[analysis]")
{
    // A 100 Hz sine at 0.5 (-6.02 dBFS) cut at its peaks: measured alone, the hard steps from and to silence
    // overshoot (Gibbs); with the surrounding samples as context the true peak is the sine's own.
    const int total = 48000;
    const double frequency = 100.0; // 480 samples per period; peaks at 120 + 480 k (positive), 360 + 480 k
    juce::AudioBuffer<float> sine (2, total);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < total; ++i)
            sine.setSample (
                ch, i, 0.5f * static_cast<float> (std::sin (2.0 * std::numbers::pi * frequency * i / analysisRate)));

    const std::int64_t begin = 120 + 480 * 20;
    const std::int64_t count = 480 * 30 + 240 + 1; // ends on a (negative) peak
    std::vector<const float*> span{sine.getReadPointer (0) + begin, sine.getReadPointer (1) + begin};
    const auto alone = vibe::analysis::measureLevels (span, count, analysisRate);
    const auto inContext = vibe::analysis::measureLevels (sine, analysisRate, begin, count);

    const double sineDb = 20.0 * std::log10 (0.5);
    INFO ("alone " << alone.truePeakDb << " dBTP, in context " << inContext.truePeakDb << " dBTP");
    CHECK (alone.truePeakDb > sineDb + 0.3);
    CHECK_THAT (inContext.truePeakDb, Catch::Matchers::WithinAbs (sineDb, 0.02));
    CHECK_THAT (inContext.channels[1].truePeakDb, Catch::Matchers::WithinAbs (sineDb, 0.02));

    // Every other statistic is that of the span alone.
    CHECK (juce::exactlyEqual (inContext.integratedLufs, alone.integratedLufs));
    CHECK (juce::exactlyEqual (inContext.samplePeakDb, alone.samplePeakDb));
    CHECK (juce::exactlyEqual (inContext.crestFactorDb, alone.crestFactorDb));
    CHECK (juce::exactlyEqual (inContext.correlation, alone.correlation));
    CHECK (juce::exactlyEqual (inContext.channels[0].rmsDb, alone.channels[0].rmsDb));

    // A span outside the buffer gives floor values.
    CHECK (vibe::analysis::measureLevels (sine, analysisRate, total - 10, 11).channels.empty());
    CHECK (vibe::analysis::measureLevels (sine, analysisRate, -1, 10).channels.empty());
    CHECK (vibe::analysis::measureLevels (sine, analysisRate, 0, 0).channels.empty());
}

TEST_CASE ("T-063 AC2 analysing a 4-bar project with 2 tracks finishes within 10 s", "[analysis][commands]")
{
    Fixture fixture;

    for (const auto& params :
         {json{{"spectrogram", json::object()}},
          json{{"target", "tracks"}, {"trackIds", {fixture.a, fixture.b}}, {"spectrogram", json::object()}}})
    {
        const auto started = std::chrono::steady_clock::now();
        const auto response = fixture.analyze (params);
        const auto seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - started).count();
        INFO (params.dump() << " took " << seconds << " s");
        REQUIRE (response.ok());
        CHECK (juce::exactlyEqual (response.value().at ("end").get<double>(), 16.0));
        CHECK (response.value().at ("spectrogram").at ("width") == 1024); // default size
        CHECK (response.value().at ("spectrogram").at ("height") == 512);
        CHECK_FALSE (response.value().at ("spectrogram").contains ("base64"));
        CHECK (seconds < 10.0);
        WARN ("T-063 AC2: " << params.dump() << " took " << seconds << " s");
    }
}

TEST_CASE ("T-063 AC3 unknown track id and empty range return invalid_params", "[analysis][commands]")
{
    Fixture fixture;

    // AC3: an unknown track id (data.path points at it).
    requireInvalidParams (fixture.analyze ({{"target", "tracks"}, {"trackIds", {fixture.a, "no-such-track"}}}),
                          "params.trackIds[1]");
    requireInvalidParams (fixture.analyze ({{"target", "tracks"}, {"trackIds", {"master"}}}), "params.trackIds[0]");

    // AC3: an empty range, and a reversed one.
    requireInvalidParams (fixture.analyze ({{"start", 4}, {"end", 4}}), "params.end");
    requireInvalidParams (fixture.analyze ({{"start", 8}, {"end", 4}}), "params.end");

    // Other invalid params.
    requireInvalidParams (fixture.analyze ({{"target", "tracks"}}), "params.trackIds");
    requireInvalidParams (fixture.analyze ({{"target", "tracks"}, {"trackIds", json::array()}}), "params.trackIds");
    requireInvalidParams (fixture.analyze ({{"trackIds", {fixture.a}}}), "params.trackIds");
    requireInvalidParams (fixture.analyze ({{"target", "loudest"}}), "params.target");
    requireInvalidParams (fixture.analyze ({{"start", 4}}), "params.end");
    requireInvalidParams (fixture.analyze ({{"end", 4}}), "params.start");
    requireInvalidParams (fixture.analyze ({{"start", -1}, {"end", 4}}), "params.start");
    requireInvalidParams (fixture.analyze ({{"start", 0}, {"end", 1e-9}}), "params.end"); // shorter than one sample
    // T-066: at most 5 minutes: 600 beats at 120 BPM is exactly 300 s; one beat more is refused.
    requireInvalidParams (fixture.analyze ({{"start", 0}, {"end", 601}}), "params.end");
    {
        const auto tooLong = fixture.analyze ({{"start", 10}, {"end", 611}});
        REQUIRE_FALSE (tooLong.ok());
        CHECK (tooLong.error().message.find ("at most 300 s (5 minutes)") != std::string::npos);
    }
    requireInvalidParams (fixture.analyze ({{"spectrogram", {{"width", 2048}}}}), "params.spectrogram.width");
    requireInvalidParams (fixture.analyze ({{"spectrogram", {{"width", 64}}}}), "params.spectrogram.width");
    requireInvalidParams (fixture.analyze ({{"spectrogram", {{"height", 1025}}}}), "params.spectrogram.height");
    requireInvalidParams (fixture.analyze ({{"spectrogram", {{"height", 0}}}}), "params.spectrogram.height");
    requireInvalidParams (fixture.analyze ({{"spectrogram", {{"colours", 3}}}}), "params.spectrogram");

    // An empty song has nothing to analyse by default; a custom range of silence is fine.
    call (fixture.dispatcher, "project.new");
    requireInvalidParams (fixture.analyze (json::object()), "params");
    const auto silence = fixture.analyze ({{"start", 0}, {"end", 2}});
    REQUIRE (silence.ok());
    CHECK (silence.value().at ("levels").at ("integratedLufs") == -160.0);
    CHECK (silence.value().at ("spectrum").at ("centroidHz") == 0.0);
    // T-064: a silent range is described as silent.
    CHECK (silence.value().at ("description").get<std::string>().starts_with ("Silent: digital silence"));
}

TEST_CASE ("T-063 analysis.analyze without a project returns no_project", "[analysis][commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    if (dispatcher.context().project() == nullptr)
    {
        const auto result = dispatcher.dispatch ("analysis.analyze", json::object());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::noProject);
    }
}

TEST_CASE ("T-063 analysis output folder keeps the newest files and is deleted with its owner", "[analysis]")
{
    vibe::test::TempDir parent;
    juce::File folder;
    std::vector<juce::File> files;
    {
        vibe::analysis::AnalysisOutputs outputs (parent.path());
        folder = outputs.folder();
        CHECK_FALSE (folder.exists()); // created on the first write
        CHECK (folder.isAChildOf (parent.path()));
        juce::MemoryBlock data ("png", 3);
        for (int i = 0; i < vibe::analysis::AnalysisOutputs::maxKeptFiles + 4; ++i)
        {
            files.push_back (outputs.write (data, "spectrogram", "png"));
            REQUIRE (files.back().existsAsFile());
        }
        CHECK (files.front().getFileName() == "spectrogram-1.png");
        for (std::size_t i = 0; i < files.size(); ++i)
            CHECK (files[i].existsAsFile() == (i >= 4));
        CHECK (folder.getNumberOfChildFiles (juce::File::findFiles) == vibe::analysis::AnalysisOutputs::maxKeptFiles);
    }
    CHECK_FALSE (folder.exists());
}

TEST_CASE ("T-063 the dispatcher deletes its analysis output folder", "[analysis][commands]")
{
    juce::File folder;
    {
        Fixture fixture;
        const auto response =
            fixture.analyze ({{"start", 0}, {"end", 1}, {"spectrogram", {{"width", 128}, {"height", 96}}}});
        REQUIRE (response.ok());
        folder = fixture.dispatcher.context().analysisOutputs().folder();
        CHECK (juce::File (juce::String (response.value().at ("spectrogram").at ("path").get<std::string>()))
                   .existsAsFile());
        // The temporary render WAV is gone; only the PNG is left.
        CHECK (folder.getNumberOfChildFiles (juce::File::findFiles) == 1);
    }
    CHECK_FALSE (folder.exists());
}
