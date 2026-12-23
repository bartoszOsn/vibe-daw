// T-059: analysis render targets (vibe::analysis::renderForAnalysis): one track, a set of tracks or the master,
// rendered for a beat range into memory on a copy of the project's Edit.
// AC1: two tracks with different notes: rendering track A alone matches the golden of A even when B is soloed.
// AC2: rendering the set {A, B} equals the sample-wise sum of A and B within 1e-5.
// AC3: rendering the master with VibeTestGain at -6 dB on the master is 6 dB below the set {A, B}.
// AC4: project.get and the undo history are unchanged after any analysis render.
// Also: a track render includes the track's fader but not its sends, the returns, the master chain or any mute/solo
// state; the master render follows mute/solo like playback; errors; the optional WAV and the temporary file.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::analysis::AnalysisRenderError;
using vibe::analysis::AnalysisRenderOptions;
using vibe::analysis::AnalysisRenderResult;
using vibe::analysis::AnalysisTarget;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double renderRate = 48000.0;
// 1.5 beats at 120 BPM = 0.75 s: one-beat notes and their release.
constexpr double rangeStart = 0.0;
constexpr double rangeEnd = 1.5;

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

float peakOf (const juce::AudioBuffer<float>& buffer)
{
    return std::max (buffer.getMagnitude (0, 0, buffer.getNumSamples()),
                     buffer.getMagnitude (1, 0, buffer.getNumSamples()));
}

double rmsOf (const juce::AudioBuffer<float>& buffer)
{
    double sum = 0.0;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            sum += static_cast<double> (buffer.getSample (ch, i)) * buffer.getSample (ch, i);
    return std::sqrt (sum / (buffer.getNumChannels() * static_cast<double> (buffer.getNumSamples())));
}

/** Largest |a - gainB * b| over both channels; the buffers must have the same shape. */
float maxDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, float gainB = 1.0f)
{
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    float diff = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            diff = std::max (diff, std::abs (a.getSample (ch, i) - gainB * b.getSample (ch, i)));
    return diff;
}

juce::AudioBuffer<float> sumOf (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    juce::AudioBuffer<float> sum (a);
    for (int ch = 0; ch < sum.getNumChannels(); ++ch)
        sum.addFrom (ch, 0, b, ch, 0, b.getNumSamples());
    return sum;
}

/** A new project with MIDI tracks "A" (C4) and "B" (G4), each with the built-in synth and one note of one beat,
    velocity 100, at beat 0. Optionally the test VST3 plugins are scanned into the catalogue first. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string a;
    std::string b;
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
        a = addSynthTrack ("A", 60);
        b = addSynthTrack ("B", 67);
    }

    std::string addSynthTrack (const std::string& name, int pitch)
    {
        const auto id = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", name}})
                            .at ("track")
                            .at ("id")
                            .get<std::string>();
        call (dispatcher, "device.addInstrument", {{"trackId", id}});
        const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", id}, {"start", 0}, {"length", 4}})
                              .at ("clip")
                              .at ("id")
                              .get<std::string>();
        call (dispatcher, "notes.add",
              {{"clipId", clip}, {"notes", {{{"pitch", pitch}, {"start", 0}, {"length", 1}, {"velocity", 100}}}}});
        return id;
    }

    std::string addReturnWithSendFrom (const std::string& sender)
    {
        const auto id =
            call (dispatcher, "track.create", {{"kind", "return"}}).at ("track").at ("id").get<std::string>();
        call (dispatcher, "send.add", {{"trackId", sender}, {"returnTrackId", id}});
        return id;
    }

    /** Adds VibeTestGain to the master and sets its gain (dB) with device.setParameter (a hosted parameter: its
        value lives only in the plugin instance until the project is saved, ADR-063). */
    void addMasterTestGain (double gainDb) { addTestGain ("master", gainDb); }

    /** As addMasterTestGain, on the given track (or "master"). */
    void addTestGain (const std::string& trackId, double gainDb)
    {
        const auto gainId = call (dispatcher, "device.addEffect", {{"trackId", trackId}, {"pluginId", testGain}})
                                .at ("device")
                                .at ("id")
                                .get<std::string>();
        std::string parameterId;
        const auto parameters = call (dispatcher, "device.listParameters", {{"deviceId", gainId}}).at ("parameters");
        for (const auto& parameter : parameters)
            if (parameter.at ("name") == "Gain")
                parameterId = parameter.at ("id").get<std::string>();
        REQUIRE_FALSE (parameterId.empty());
        call (dispatcher, "device.setParameter",
              {{"deviceId", gainId}, {"parameterId", parameterId}, {"value", gainDb}});
    }

    vibe::model::Project& project() { return *dispatcher.context().project(); }

    AnalysisRenderResult tryRender (const AnalysisTarget& target, double start = rangeStart, double end = rangeEnd,
                                    AnalysisRenderOptions options = {})
    {
        options.sampleRate = renderRate;
        options.blockSize = 512;
        if (options.scratchFolder == juce::File{})
            options.scratchFolder = testEngine.tempDir().path();
        auto result = vibe::analysis::renderForAnalysis (project(), target, start, end, options);
        pumpMessageLoop (5);
        return result;
    }

    juce::AudioBuffer<float> render (const AnalysisTarget& target)
    {
        auto result = tryRender (target);
        INFO (result.message);
        REQUIRE (result.ok());
        CHECK (juce::exactlyEqual (result.sampleRate, renderRate));
        REQUIRE (result.audio.getNumChannels() == 2);
        REQUIRE (result.audio.getNumSamples() ==
                 static_cast<int> (std::llround ((rangeEnd - rangeStart) * 0.5 * renderRate)));
        return result.audio;
    }

    /** The live project's master as project.render would produce it (renderToWav on the project's own Edit). */
    juce::AudioBuffer<float> renderProjectMaster()
    {
        const auto file = testEngine.tempDir().file ("project-master.wav");
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        options.blockSize = 512;
        const tracktion::TimeRange range (tracktion::TimePosition::fromSeconds (rangeStart * 0.5),
                                          tracktion::TimePosition::fromSeconds (rangeEnd * 0.5));
        const auto result = vibe::renderToWav (project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        pumpMessageLoop (5);
        return buffer;
    }

    /** Everything an analysis render must leave alone: project.get (incl. dirty), the history and its step count. */
    std::string observableState()
    {
        auto& p = project();
        return call (dispatcher, "project.get").dump() + "\n" + call (dispatcher, "edit.getHistory").dump() + "\n" +
               std::to_string (p.undoManager().getUndoDescriptions().size()) + "/" +
               std::to_string (p.undoManager().getRedoDescriptions().size()) + "/" +
               std::to_string (p.savePoint().redoStepCount()) + "/" + (p.savePoint().isDirty() ? "dirty" : "clean");
    }
};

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

TEST_CASE ("T-059 AC1 rendering track A alone matches the golden of A even when B is soloed in the project (golden)",
           "[analysis][render][golden]")
{
    Fixture f;
    const auto unsoloed = f.render (AnalysisTarget::tracks ({f.a}));
    REQUIRE (peakOf (unsoloed) > 0.1f);

    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", true}});
    const auto trackA = f.render (AnalysisTarget::tracks ({f.a}));
    checkGolden (f, trackA, "analysis-track-a-synth-c4-1beat-mono-16bit.wav");

    // B's solo changes nothing, and the result is A's own sound: the master with A soloed (master chain at unity).
    CHECK (maxDifference (trackA, unsoloed) < 1.0e-6f);
    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", false}});
    call (f.dispatcher, "track.setSolo", {{"trackId", f.a}, {"soloed", true}});
    CHECK (maxDifference (trackA, f.renderProjectMaster()) < 1.0e-6f);
    // ... and differs from B's sound.
    CHECK (maxDifference (trackA, f.render (AnalysisTarget::tracks ({f.b}))) > 0.1f);
}

TEST_CASE ("T-059 AC2 rendering the set {A, B} equals the sample-wise sum of A and B within 1e-5", "[analysis][render]")
{
    Fixture f;
    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", true}}); // ignored by track renders
    const auto trackA = f.render (AnalysisTarget::tracks ({f.a}));
    const auto trackB = f.render (AnalysisTarget::tracks ({f.b}));
    REQUIRE (peakOf (trackA) > 0.1f);
    REQUIRE (peakOf (trackB) > 0.1f);

    const auto set = f.render (AnalysisTarget::tracks ({f.a, f.b}));
    const auto diff = maxDifference (set, sumOf (trackA, trackB));
    INFO ("largest difference " << diff);
    CHECK (diff <= 1.0e-5f);

    // Order and duplicates do not matter.
    CHECK (maxDifference (f.render (AnalysisTarget::tracks ({f.b, f.a, f.b})), set) <= 1.0e-6f);
}

TEST_CASE ("T-059 AC3 rendering the master with VibeTestGain at -6 dB on the master is 6 dB below the set {A, B}",
           "[analysis][render][master][vst3]")
{
    Fixture f (true);
    f.addMasterTestGain (-6.0);

    const auto set = f.render (AnalysisTarget::tracks ({f.a, f.b}));
    const auto master = f.render (AnalysisTarget::master());
    REQUIRE (peakOf (set) > 0.1f);

    const auto peakChange = toDb (peakOf (master)) - toDb (peakOf (set));
    const auto rmsChange = toDb (rmsOf (master)) - toDb (rmsOf (set));
    INFO ("peak change " << peakChange << " dB, RMS change " << rmsChange << " dB");
    CHECK (std::abs (peakChange + 6.0) <= 0.05);
    CHECK (std::abs (rmsChange + 6.0) <= 0.05);
    // Sample by sample: the set scaled by the gain (the parameter's -6 dB may be off by its display resolution).
    const auto gain = static_cast<float> (rmsOf (master) / rmsOf (set));
    CHECK (maxDifference (master, set, gain) <= 1.0e-4f);

    // The master render is the project's master: the same as rendering the live Edit.
    CHECK (maxDifference (master, f.renderProjectMaster()) <= 1.0e-6f);
}

TEST_CASE ("T-059 AC4 project.get and the undo history are unchanged after any analysis render",
           "[analysis][render][undo][vst3]")
{
    Fixture f (true);
    f.addMasterTestGain (-6.0);
    const auto ret = f.addReturnWithSendFrom (f.a);
    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", true}});
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -3}});
    call (f.dispatcher, "edit.undo"); // leaves a redo step
    REQUIRE (call (f.dispatcher, "edit.getHistory").at ("canRedo") == true);

    const auto before = f.observableState();
    CHECK (f.project().savePoint().isDirty());

    const std::vector<AnalysisTarget> targets{AnalysisTarget::tracks ({f.a}), AnalysisTarget::tracks ({f.a, f.b}),
                                              AnalysisTarget::tracks ({ret}), AnalysisTarget::master()};
    for (const auto& target : targets)
    {
        const auto result = f.tryRender (target);
        INFO (result.message);
        REQUIRE (result.ok());
        CHECK (f.observableState() == before);
    }
    // Failed renders change nothing either.
    CHECK_FALSE (f.tryRender (AnalysisTarget::tracks ({"999"})).ok());
    CHECK_FALSE (f.tryRender (AnalysisTarget::master(), 2.0, 1.0).ok());
    CHECK (f.observableState() == before);

    // The history still works: the redo step is the volume change.
    CHECK (call (f.dispatcher, "edit.redo").at ("applied") == true);
    CHECK (juce::exactlyEqual (call (f.dispatcher, "project.get").at ("tracks").at (0).at ("volumeDb").get<double>(),
                               -3.0));

    // A saved project stays clean.
    const auto folder = f.testEngine.tempDir().file ("song.vibe");
    call (f.dispatcher, "project.save", {{"path", folder.getFullPathName().toStdString()}});
    REQUIRE_FALSE (f.project().savePoint().isDirty());
    const auto saved = f.observableState();
    REQUIRE (f.tryRender (AnalysisTarget::master()).ok());
    REQUIRE (f.tryRender (AnalysisTarget::tracks ({f.b})).ok());
    CHECK (f.observableState() == saved);
}

TEST_CASE ("T-059 a track render uses the current state of the hosted plugins on the rendered tracks",
           "[analysis][render][vst3]")
{
    // The copy is reduced to the target before hosted plugin state is read (review finding #2): the plugins left in
    // it still get their live (unsaved) state; the gains on B and the master are left out of the render.
    Fixture f (true);
    const auto plain = f.render (AnalysisTarget::tracks ({f.a}));
    f.addTestGain (f.a, -6.0);
    f.addTestGain (f.b, -20.0);
    f.addMasterTestGain (-12.0);

    const auto withGain = f.render (AnalysisTarget::tracks ({f.a}));
    REQUIRE (peakOf (plain) > 0.1f);
    const auto rmsChange = toDb (rmsOf (withGain)) - toDb (rmsOf (plain));
    INFO ("RMS change " << rmsChange << " dB");
    CHECK (std::abs (rmsChange + 6.0) <= 0.05);
    const auto gain = static_cast<float> (rmsOf (withGain) / rmsOf (plain));
    CHECK (maxDifference (withGain, plain, gain) <= 1.0e-4f);
}

TEST_CASE ("T-059 a track render includes its fader but not its sends, the returns, the master chain or mute",
           "[analysis][render]")
{
    Fixture f;
    const auto baseline = f.render (AnalysisTarget::tracks ({f.a}));
    REQUIRE (peakOf (baseline) > 0.1f);

    // Own mute and the master chain are ignored.
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", -12}});
    CHECK (maxDifference (f.render (AnalysisTarget::tracks ({f.a})), baseline) < 1.0e-6f);
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", false}});
    call (f.dispatcher, "mixer.setVolume", {{"trackId", "master"}, {"volumeDb", 0}});

    // The send to a return is left out of the track render; the master has A twice (dry + the return at 0 dB).
    const auto ret = f.addReturnWithSendFrom (f.a);
    call (f.dispatcher, "track.setMute", {{"trackId", f.b}, {"muted", true}});
    CHECK (maxDifference (f.render (AnalysisTarget::tracks ({f.a})), baseline) < 1.0e-6f);
    CHECK (maxDifference (f.render (AnalysisTarget::master()), baseline, 2.0f) < 1.0e-5f);
    // A return alone has no input (its senders are not rendered).
    CHECK (juce::exactlyEqual (peakOf (f.render (AnalysisTarget::tracks ({ret}))), 0.0f));

    // The track's own fader is included.
    call (f.dispatcher, "mixer.setVolume", {{"trackId", f.a}, {"volumeDb", -6}});
    const auto change = toDb (peakOf (f.render (AnalysisTarget::tracks ({f.a})))) - toDb (peakOf (baseline));
    INFO ("peak change " << change << " dB");
    CHECK (std::abs (change + 6.0) <= 0.05);
    call (f.dispatcher, "mixer.setPan", {{"trackId", f.a}, {"pan", -1}});
    const auto panned = f.render (AnalysisTarget::tracks ({f.a}));
    CHECK (panned.getMagnitude (1, 0, panned.getNumSamples()) < 1.0e-5f);
}

TEST_CASE ("T-059 the master render follows the project's mute and solo like playback", "[analysis][render][master]")
{
    Fixture f;
    const auto trackB = f.render (AnalysisTarget::tracks ({f.b}));
    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", true}});
    CHECK (maxDifference (f.render (AnalysisTarget::master()), trackB) < 1.0e-6f);

    call (f.dispatcher, "track.setSolo", {{"trackId", f.b}, {"soloed", false}});
    call (f.dispatcher, "track.setMute", {{"trackId", f.a}, {"muted", true}});
    CHECK (maxDifference (f.render (AnalysisTarget::master()), trackB) < 1.0e-6f);
    CHECK (maxDifference (f.render (AnalysisTarget::master()), f.renderProjectMaster()) < 1.0e-6f);
}

TEST_CASE ("T-059 analysis render ranges, errors, the kept WAV and the temporary file", "[analysis][render]")
{
    Fixture f;

    SECTION ("invalid targets")
    {
        const auto empty = f.tryRender (AnalysisTarget::tracks ({}));
        CHECK (empty.error == AnalysisRenderError::invalidTarget);
        const auto unknown = f.tryRender (AnalysisTarget::tracks ({f.a, "12345"}));
        CHECK (unknown.error == AnalysisRenderError::invalidTarget);
        CHECK (unknown.message.find ("12345") != std::string::npos);
        CHECK (f.tryRender (AnalysisTarget::tracks ({"master"})).error == AnalysisRenderError::invalidTarget);
    }

    SECTION ("invalid ranges")
    {
        CHECK (f.tryRender (AnalysisTarget::master(), 1.0, 1.0).error == AnalysisRenderError::invalidRange);
        CHECK (f.tryRender (AnalysisTarget::master(), 2.0, 1.0).error == AnalysisRenderError::invalidRange);
        CHECK (f.tryRender (AnalysisTarget::master(), -1.0, 1.0).error == AnalysisRenderError::invalidRange);
        CHECK (f.tryRender (AnalysisTarget::master(), 0.0, std::nan ("")).error == AnalysisRenderError::invalidRange);
        CHECK (f.tryRender (AnalysisTarget::master(), 0.0, 1.0e-6).error == AnalysisRenderError::invalidRange);
    }

    SECTION ("a range longer than maxAnalysisRangeSeconds is refused as invalidRange before rendering")
    {
        call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 60}}); // 1 beat = 1 s
        const auto tooLong = f.tryRender (AnalysisTarget::master(), 0.0, vibe::analysis::maxAnalysisRangeSeconds + 1.0);
        CHECK (tooLong.error == AnalysisRenderError::invalidRange);
        CHECK (tooLong.message.find ("longer") != std::string::npos);
        const auto tooLongTrack =
            f.tryRender (AnalysisTarget::tracks ({f.a}), 100.0, 100.0 + vibe::analysis::maxAnalysisRangeSeconds + 0.5);
        CHECK (tooLongTrack.error == AnalysisRenderError::invalidRange);
    }

    SECTION ("unsupported sample rates and block sizes are invalidArgument, not renderFailed")
    {
        const auto renderWith = [&f] (double sampleRate, int blockSize)
        {
            AnalysisRenderOptions options;
            options.sampleRate = sampleRate;
            options.blockSize = blockSize;
            options.scratchFolder = f.testEngine.tempDir().path();
            auto result = vibe::analysis::renderForAnalysis (f.project(), AnalysisTarget::tracks ({f.a}), rangeStart,
                                                             rangeEnd, options);
            pumpMessageLoop (5);
            return result;
        };
        for (const auto rate :
             {0.0, 7999.0, 384001.0, -48000.0, std::nan (""), std::numeric_limits<double>::infinity()})
        {
            const auto result = renderWith (rate, 512);
            INFO ("sample rate " << rate);
            CHECK (result.error == AnalysisRenderError::invalidArgument);
            CHECK (result.message.find ("sample rate") != std::string::npos);
        }
        for (const auto block : {0, 15, 8193, -512})
        {
            const auto result = renderWith (48000.0, block);
            INFO ("block size " << block);
            CHECK (result.error == AnalysisRenderError::invalidArgument);
            CHECK (result.message.find ("block size") != std::string::npos);
        }
        // The limits themselves are accepted.
        CHECK (renderWith (vibe::analysis::minAnalysisSampleRate, vibe::analysis::minAnalysisBlockSize).ok());
        CHECK (renderWith (48000.0, vibe::analysis::maxAnalysisBlockSize).ok());
    }

    SECTION ("a later range is the matching part of a longer render; the length follows the tempo")
    {
        // An audio track (a sample-exact source; a restarted synth note would start a new oscillator phase).
        const auto audio = call (f.dispatcher, "track.create", {{"kind", "audio"}, {"name", "Sine"}})
                               .at ("track")
                               .at ("id")
                               .get<std::string>();
        const auto wav = f.testEngine.tempDir().file ("sine.wav");
        REQUIRE (vibe::test::writeWav (wav, vibe::test::sineBuffer (2.0, 440.0, renderRate, 1, 0.5f), renderRate, 32));
        call (f.dispatcher, "clip.importAudio",
              {{"trackId", audio}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        call (f.dispatcher, "transport.setTempo", {{"tempoBpm", 60}});

        const auto whole = f.tryRender (AnalysisTarget::tracks ({audio}), 0.0, 1.0);
        REQUIRE (whole.ok());
        CHECK (whole.audio.getNumSamples() == 48000); // one beat at 60 BPM
        const auto part = f.tryRender (AnalysisTarget::tracks ({audio}), 0.5, 1.0);
        REQUIRE (part.ok());
        REQUIRE (part.audio.getNumSamples() == 24000);
        REQUIRE (peakOf (part.audio) > 0.4f);
        float diff = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 24000; ++i)
                diff = std::max (diff, std::abs (part.audio.getSample (ch, i) - whole.audio.getSample (ch, 24000 + i)));
        INFO ("largest difference " << diff);
        CHECK (diff < 1.0e-5f);
    }

    SECTION ("the WAV is kept only when asked for; no temporary file is left behind")
    {
        const auto scratch = f.testEngine.tempDir().file ("scratch");
        REQUIRE (scratch.createDirectory());
        AnalysisRenderOptions options;
        options.scratchFolder = scratch;
        const auto inMemory = f.tryRender (AnalysisTarget::tracks ({f.a}), rangeStart, rangeEnd, options);
        REQUIRE (inMemory.ok());
        CHECK (inMemory.wavFile == juce::File{});
        CHECK (scratch.getNumberOfChildFiles (juce::File::findFilesAndDirectories) == 0);

        options.keepWavAt = f.testEngine.tempDir().file ("kept.wav");
        const auto kept = f.tryRender (AnalysisTarget::tracks ({f.a}), rangeStart, rangeEnd, options);
        REQUIRE (kept.ok());
        CHECK (kept.wavFile == options.keepWavAt);
        REQUIRE (kept.wavFile.existsAsFile());
        CHECK (scratch.getNumberOfChildFiles (juce::File::findFilesAndDirectories) == 0);

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (kept.wavFile));
        REQUIRE (reader != nullptr);
        CHECK (reader->numChannels == 2);
        CHECK (reader->bitsPerSample == 32);
        juce::AudioBuffer<float> fromFile (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&fromFile, 0, fromFile.getNumSamples(), 0, true, true));
        CHECK (juce::exactlyEqual (maxDifference (fromFile, inMemory.audio), 0.0f));
    }
}
