// T-072: metronome and count-in (transport.setMetronome).
// AC1: real-time headless playback with the metronome on produces clicks at beat times +-1 ms on the master tap
//      (the null device's OutputTap: everything the engine sends to the audio output).
// AC2: project.render (and export.audio, analysis renders) with the metronome on are sample-identical to off.
// AC3: the settings appear in transport.get.

#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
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

void callExpectingError (CommandDispatcher& dispatcher, std::string_view method, const json& params, ErrorCode expected,
                         const std::string& expectedPath)
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    CHECK (result.error().data.at ("path").get<std::string>() == expectedPath);
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

json metronomeJson (bool enabled, int countInBars, double levelDb)
{
    return {{"enabled", enabled}, {"countInBars", countInBars}, {"levelDb", levelDb}};
}

void pumpFor (double seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double> (seconds);
    while (std::chrono::steady_clock::now() < end)
        pumpMessageLoop (10);
}

juce::AudioBuffer<float> readAll (const juce::File& file)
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

/** True if both buffers have the same shape and bit-identical samples. */
bool sampleIdentical (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    if (a.getNumChannels() != b.getNumChannels() || a.getNumSamples() != b.getNumSamples())
        return false;
    for (int channel = 0; channel < a.getNumChannels(); ++channel)
        if (std::memcmp (a.getReadPointer (channel), b.getReadPointer (channel),
                         sizeof (float) * static_cast<size_t> (a.getNumSamples())) != 0)
            return false;
    return true;
}

float peakOf (const juce::AudioBuffer<float>& buffer)
{
    float peak = 0.0f;
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        peak = std::max (peak, buffer.getMagnitude (channel, 0, buffer.getNumSamples()));
    return peak;
}

/** A MIDI track with the built-in synth playing a few notes over the first bar. Returns the track id. */
std::string addSynthPhrase (CommandDispatcher& dispatcher)
{
    const auto track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (dispatcher, "device.addInstrument", {{"trackId", track}});
    const auto clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0.0}, {"length", 4.0}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    call (dispatcher, "notes.add",
          {{"clipId", clip},
           {"notes", json::array ({{{"pitch", 60}, {"start", 0.0}, {"length", 1.0}, {"velocity", 100}},
                                   {{"pitch", 64}, {"start", 1.0}, {"length", 1.0}, {"velocity", 90}},
                                   {{"pitch", 67}, {"start", 2.5}, {"length", 1.0}, {"velocity", 80}}})}});
    return track;
}

/** The master tap of the test: copies the first `capacity` output samples of the null device (all channels) into
    preallocated memory. Audio thread: no allocation, locks or I/O. */
class CaptureTap final : public vibe::audio::OutputTap
{
public:
    CaptureTap (int numChannels, int capacitySamples)
        : samples (numChannels, capacitySamples)
    {
        samples.clear();
    }

    void outputBlock (std::int64_t streamSample, const float* const* channels, int numChannels,
                      int numSamples) noexcept override
    {
        const int start = written.load (std::memory_order_relaxed);
        if (start > 0 && streamSample != nextStreamSample)
            gaps.fetch_add (1, std::memory_order_relaxed);
        nextStreamSample = streamSample + numSamples;
        if (const auto stallMs = stall.exchange (0, std::memory_order_relaxed); stallMs > 0)
            std::this_thread::sleep_for (std::chrono::milliseconds (stallMs));
        const int todo = std::min (numSamples, samples.getNumSamples() - start);
        if (todo <= 0)
            return;
        for (int channel = 0; channel < std::min (numChannels, samples.getNumChannels()); ++channel)
            std::memcpy (samples.getWritePointer (channel, start), channels[channel],
                         sizeof (float) * static_cast<size_t> (todo));
        written.store (start + todo, std::memory_order_release);
    }

    [[nodiscard]] int samplesWritten() const noexcept { return written.load (std::memory_order_acquire); }
    /** Runs the message loop until `count` samples are captured; false if that takes more than 30 s. */
    [[nodiscard]] bool waitForSamples (int count) const
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds (30);
        while (samplesWritten() < count)
        {
            if (std::chrono::steady_clock::now() >= end)
                return false;
            pumpMessageLoop (10);
        }
        return true;
    }
    [[nodiscard]] const juce::AudioBuffer<float>& buffer() const noexcept { return samples; }
    /** Times a block did not start where the one before it ended (T-194): 0 = the capture is one piece. */
    [[nodiscard]] int gapCount() const noexcept { return gaps.load (std::memory_order_relaxed); }

    /** T-194: holds up the audio thread once, in the next block, as a busy machine does. */
    void stallNextBlock (int milliseconds) noexcept { stall.store (milliseconds, std::memory_order_relaxed); }

private:
    juce::AudioBuffer<float> samples;
    std::atomic<int> written{0};
    std::atomic<int> gaps{0};
    std::atomic<int> stall{0};
    std::int64_t nextStreamSample = 0; // audio thread
};

/** Detaches a tap from the device when it goes out of scope (before the tap is destroyed). */
struct ScopedTap
{
    vibe::audio::NullRealtimeAudioIODevice& device;
    ScopedTap (vibe::audio::NullRealtimeAudioIODevice& d, vibe::audio::OutputTap& tap)
        : device (d)
    {
        device.setOutputTap (&tap);
    }
    ~ScopedTap() { device.setOutputTap (nullptr); }
    ScopedTap (const ScopedTap&) = delete;
    ScopedTap& operator= (const ScopedTap&) = delete;
};

struct Onset
{
    int index = 0;       ///< first sample above the threshold
    int peakIndex = 0;   ///< loudest sample in the following 20 ms
    float peak = 0.0f;   ///< its magnitude
    int loudSamples = 0; ///< samples above the threshold in the following 20 ms
};

/** Sound onsets in `signal[0, length)`: a sample above `threshold` after at least `minGap` samples below it. */
std::vector<Onset> findOnsets (const float* signal, int length, float threshold, int minGap, int window)
{
    std::vector<Onset> onsets;
    int quiet = minGap;
    for (int i = 0; i < length; ++i)
    {
        if (std::abs (signal[i]) <= threshold)
        {
            ++quiet;
            continue;
        }
        if (quiet >= minGap)
        {
            Onset onset;
            onset.index = i;
            for (int j = i; j < std::min (length, i + window); ++j)
            {
                const auto magnitude = std::abs (signal[j]);
                if (magnitude > threshold)
                    ++onset.loudSamples;
                if (magnitude > onset.peak)
                {
                    onset.peak = magnitude;
                    onset.peakIndex = j;
                }
            }
            onsets.push_back (onset);
        }
        quiet = 0;
    }
    return onsets;
}
} // namespace

TEST_CASE ("T-072 AC3 transport.get reports the metronome settings set by transport.setMetronome",
           "[commands][transport][metronome]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");

    // A new project: off, no count-in, -6 dB.
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (false, 0, -6.0));

    // The command returns the transport state with the new settings; omitted fields stay unchanged.
    auto state = call (dispatcher, "transport.setMetronome", {{"enabled", true}});
    CHECK (state.at ("metronome") == metronomeJson (true, 0, -6.0));
    state = call (dispatcher, "transport.setMetronome", {{"countInBars", 2}, {"levelDb", -9.5}});
    CHECK (state.at ("metronome") == metronomeJson (true, 2, -9.5));
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (true, 2, -9.5));
    CHECK (call (dispatcher, "transport.setMetronome").at ("metronome") == metronomeJson (true, 2, -9.5));

    // Tracktion's click track follows: level as linear gain, accent on downbeats, click also during playback.
    auto& edit = dispatcher.context().requireProject().edit();
    CHECK (edit.clickTrackEnabled.get());
    CHECK (edit.clickTrackGain.get() == Catch::Approx (std::pow (10.0, -9.5 / 20.0)).margin (1e-6));
    CHECK (edit.clickTrackEmphasiseBars.get());
    CHECK_FALSE (edit.clickTrackRecordingOnly.get());

    // Validation.
    callExpectingError (dispatcher, "transport.setMetronome", {{"countInBars", 3}}, ErrorCode::invalidParams,
                        "params.countInBars");
    callExpectingError (dispatcher, "transport.setMetronome", {{"countInBars", -1}}, ErrorCode::invalidParams,
                        "params.countInBars");
    callExpectingError (dispatcher, "transport.setMetronome", {{"levelDb", 0.5}}, ErrorCode::invalidParams,
                        "params.levelDb");
    callExpectingError (dispatcher, "transport.setMetronome", {{"levelDb", -12.5}}, ErrorCode::invalidParams,
                        "params.levelDb");
    callExpectingError (dispatcher, "transport.setMetronome", {{"enabled", "yes"}}, ErrorCode::invalidParams,
                        "params.enabled");
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (true, 2, -9.5));

    // Not undoable and not a project change: no undo step, project stays clean.
    auto& project = dispatcher.context().requireProject();
    CHECK_FALSE (project.undoManager().canUndo());
    CHECK (call (dispatcher, "project.get").at ("dirty") == false);
    CHECK (call (dispatcher, "edit.undo").at ("applied") == false); // nothing to undo
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (true, 2, -9.5));

    // Not batchable (only undoable commands are).
    const auto batched = dispatcher.dispatch (
        "edit.batch",
        {{"commands", json::array ({{{"method", "transport.setMetronome"}, {"params", {{"enabled", false}}}}})}});
    CHECK_FALSE (batched.ok());

    // project.new starts with the defaults again.
    call (dispatcher, "project.new");
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (false, 0, -6.0));
}

TEST_CASE ("T-072 metronome settings are saved with the project and kept by version.switch",
           "[commands][transport][metronome][project][file]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto folder = testEngine.tempDir().file ("click.vibe");

    call (dispatcher, "project.new");
    call (dispatcher, "transport.setMetronome", metronomeJson (true, 1, -3.0));
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});

    call (dispatcher, "project.new");
    call (dispatcher, "project.open", {{"path", pathOf (folder)}});
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (true, 1, -3.0));
    CHECK (call (dispatcher, "project.get").at ("dirty") == false);

    // version.switch replaces the project but keeps the transport, including the metronome.
    const auto version = call (dispatcher, "version.save", {{"name", "a"}}).at ("version").at ("id").get<std::string>();
    call (dispatcher, "transport.setMetronome", metronomeJson (false, 2, -9.0));
    call (dispatcher, "version.switch", {{"id", version}});
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (false, 2, -9.0));
}

TEST_CASE ("T-072 applyCountIn gives Tracktion's record the project's count-in bars", "[transport][metronome]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"timeSignature", {{"numerator", 3}, {"denominator", 4}}}});
    auto& edit = dispatcher.context().requireProject().edit();

    for (const int bars : {2, 1, 0})
    {
        call (dispatcher, "transport.setMetronome", {{"countInBars", bars}});
        vibe::model::applyCountIn (edit);
        CHECK (edit.getNumCountInBeats() == 3 * bars);
    }
}

TEST_CASE ("T-072 a record count-in does not leak Tracktion's engine-wide count-in mode into play and positioning",
           "[transport][metronome][realtime]")
{
    using CountIn = tracktion::Edit::CountIn;
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    CommandDispatcher dispatcher (testEngine.engine());
    // 3/4 at 120 BPM: one bar of count-in = 3 beats = 1.5 s.
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}, {"timeSignature", {{"numerator", 3}, {"denominator", 4}}}});
    call (dispatcher, "transport.setMetronome", {{"countInBars", 1}});
    auto& edit = dispatcher.context().requireProject().edit();
    auto& transport = edit.getTransport();
    pumpMessageLoop (300); // let Tracktion settle its device and playback graph

    // The engine starts with no count-in, whatever the project says.
    CHECK (edit.getCountInMode() == CountIn::none);

    // While applied, Tracktion clamps positions to minus the count-in (minus 0.5 s): that is what must not leak.
    {
        const vibe::model::ScopedCountIn countIn (edit);
        CHECK (edit.getNumCountInBeats() == 3);
        transport.setPosition (tracktion::TimePosition::fromSeconds (-10.0));
        CHECK (transport.getPosition().inSeconds() == Catch::Approx (-2.0).margin (1e-6));
        transport.setPosition (tracktion::TimePosition());
    }
    CHECK (edit.getCountInMode() == CountIn::none);

    // A record as T-073 does it: record() inside the scope still counts in fully after the scope has ended.
    {
        const vibe::model::ScopedCountIn countIn (edit);
        transport.record (false, true);
    }
    CHECK (edit.getCountInMode() == CountIn::none);
    REQUIRE (transport.isRecording());
    // Pre-roll: 3.5 beats (Tracktion adds half a beat) = 1.75 s before the record start.
    CHECK (transport.getPosition().inSeconds() == Catch::Approx (-1.75).margin (0.05));
    pumpFor (0.5);
    const auto duringCountIn = transport.getPosition().inSeconds();
    CHECK (duringCountIn > -1.6);
    CHECK (duringCountIn < -0.9);
    call (dispatcher, "transport.stop");
    CHECK (edit.getCountInMode() == CountIn::none);

    // Afterwards: positions clamp as without count-in, and transport.play starts at the position (no pre-roll).
    transport.setPosition (tracktion::TimePosition::fromSeconds (-10.0));
    CHECK (transport.getPosition().inSeconds() == Catch::Approx (-0.5).margin (1e-6));
    call (dispatcher, "transport.setPosition", {{"position", 0.0}});
    CHECK (transport.getPosition().inSeconds() == Catch::Approx (0.0).margin (1e-6));
    call (dispatcher, "transport.play");
    CHECK (transport.getPosition().inSeconds() >= 0.0);
    pumpFor (0.3);
    CHECK (transport.getPosition().inSeconds() > 0.1);
    CHECK (transport.getPosition().inSeconds() < 1.0);
    call (dispatcher, "transport.stop");
}

TEST_CASE ("T-072 the engine resets a count-in mode persisted by an earlier run", "[transport][metronome]")
{
    using CountIn = tracktion::Edit::CountIn;
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = vibe::AudioDeviceMode::none;

    {
        // A run that ended inside a record() count-in (e.g. a crash) leaves the mode in the settings file.
        vibe::EngineHost host (options);
        auto& storage = host.engine().getPropertyStorage();
        storage.setProperty (tracktion::SettingID::countInMode, static_cast<int> (CountIn::twoBar));
        storage.flushSettingsToDisk();
    }
    vibe::EngineHost host (options);
    CHECK (static_cast<int> (host.engine().getPropertyStorage().getProperty (tracktion::SettingID::countInMode)) ==
           static_cast<int> (CountIn::none));
}

TEST_CASE ("T-072 a project saved before T-072 opens with the default -6 dB click level and no count-in",
           "[commands][transport][metronome][project][file]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto folder = testEngine.tempDir().file ("old.vibe");
    call (dispatcher, "project.new");
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});

    // Make the saved CLICKTRACK look like one written before T-072: no Vibe properties, Tracktion's `level` seeded
    // from its engine-wide last click level (0.6 = -4.44 dB), and the click switched on.
    const auto editFile = folder.getChildFile (vibe::model::projectFiles::editFileName);
    auto xml = juce::parseXML (editFile);
    REQUIRE (xml != nullptr);
    auto* click = xml->getChildByName ("CLICKTRACK");
    REQUIRE (click != nullptr);
    REQUIRE (click->hasAttribute ("vibeLevelDb"));
    click->removeAttribute ("vibeLevelDb");
    click->removeAttribute ("vibeCountInBars");
    click->setAttribute ("level", 0.6);
    click->setAttribute ("active", 1);
    REQUIRE (xml->writeTo (editFile));

    call (dispatcher, "project.new");
    call (dispatcher, "project.open", {{"path", pathOf (folder)}});
    CHECK (call (dispatcher, "transport.get").at ("metronome") == metronomeJson (true, 0, -6.0));
    // Tracktion's gain follows the reported level, and opening does not make the project dirty.
    auto& edit = dispatcher.context().requireProject().edit();
    CHECK (edit.clickTrackGain.get() == Catch::Approx (std::pow (10.0, -6.0 / 20.0)).margin (1e-6));
    CHECK (call (dispatcher, "project.get").at ("dirty") == false);
}

TEST_CASE ("T-072 AC2 project.render, export.audio and analysis renders with the metronome on are sample-identical "
           "to off",
           "[commands][transport][metronome][render][realtime]")
{
    // A real-time device, so the live playback graph has Tracktion's click node.
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new", {{"tempoBpm", 120.0}});
    addSynthPhrase (dispatcher);
    pumpMessageLoop (200);

    const auto renderAll = [&] (const std::string& suffix)
    {
        const auto wav = testEngine.tempDir().file ("render-" + suffix + ".wav");
        const auto exported = testEngine.tempDir().file ("export-" + suffix + ".wav");
        call (dispatcher, "project.render", {{"path", pathOf (wav)}, {"start", 0.0}, {"end", 8.0}});
        call (dispatcher, "export.audio",
              {{"path", pathOf (exported)}, {"format", "wav"}, {"bitDepth", "32f"}, {"start", 0.0}, {"end", 8.0}});
        auto analysis = vibe::analysis::renderForAnalysis (dispatcher.context().requireProject(),
                                                           vibe::analysis::AnalysisTarget::master(), 0.0, 8.0);
        REQUIRE (analysis.ok());
        return std::vector<juce::AudioBuffer<float>>{readAll (wav), readAll (exported), std::move (analysis.audio)};
    };

    const auto off = renderAll ("off");
    REQUIRE (peakOf (off[0]) > 0.01f); // the phrase is audible

    // Metronome on at full level with count-in, and playing with it before the render.
    call (dispatcher, "transport.setMetronome", metronomeJson (true, 2, 0.0));
    call (dispatcher, "transport.play");
    pumpFor (0.3);
    const auto on = renderAll ("on");

    CHECK (sampleIdentical (on[0], off[0])); // project.render
    CHECK (sampleIdentical (on[1], off[1])); // export.audio
    CHECK (sampleIdentical (on[2], off[2])); // analysis render (master)
    CHECK (call (dispatcher, "transport.get").at ("metronome").at ("enabled") == true);
}

TEST_CASE ("T-072 AC1 real-time headless playback with the metronome on produces clicks at beat times within 1 ms "
           "on the master tap",
           "[commands][transport][metronome][realtime]")
{
    constexpr double sampleRate = 48000.0;
    constexpr double tempoBpm = 100.0;
    constexpr int beatSamples = 28800;   // 0.6 s at 100 BPM
    constexpr int toleranceSamples = 48; // 1 ms
    constexpr double levelDb = -6.0;
    constexpr double referenceBeat = 0.75; // the reference impulse, between two clicks
    const int stallMs = GENERATE (0, 120); // T-194
    CAPTURE (stallMs);

    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    auto* device = testEngine.engineHost().nullAudioDevice();
    REQUIRE (device != nullptr);
    REQUIRE (device->getCurrentSampleRate() == Catch::Approx (sampleRate));

    CommandDispatcher dispatcher (testEngine.engine());
    // 3/4: the accent falls on beats 0, 3, 6, ...
    call (dispatcher, "project.new",
          {{"tempoBpm", tempoBpm}, {"timeSignature", {{"numerator", 3}, {"denominator", 4}}}});

    // Reference for the project timeline in the output: an audio clip at beat 0 with one impulse at beat 0.75.
    juce::AudioBuffer<float> impulse (1, static_cast<int> (sampleRate));
    impulse.clear();
    impulse.setSample (0, static_cast<int> (referenceBeat * beatSamples), 0.8f);
    const auto impulseFile = testEngine.tempDir().file ("impulse.wav");
    REQUIRE (vibe::test::writeWav (impulseFile, impulse, sampleRate, 24));
    const auto audioTrack =
        call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    call (dispatcher, "clip.importAudio",
          {{"trackId", audioTrack}, {"filePath", pathOf (impulseFile)}, {"start", 0.0}});

    call (dispatcher, "transport.setMetronome", {{"enabled", true}, {"levelDb", levelDb}});
    pumpMessageLoop (300); // let Tracktion settle its device and playback graph

    CaptureTap tap (2, static_cast<int> (8.0 * sampleRate));
    auto& project = dispatcher.context().requireProject();
    int offBefore = 0;
    int offAfter = 0;
    {
        const ScopedTap attached (*device, tap);
        pumpFor (0.1);
        const int beforePlay = tap.samplesWritten();
        call (dispatcher, "transport.play");
        // T-194: the test runs on the device's samples, not on the wall clock. When a busy machine holds the audio
        // thread up for more than 50 ms, the null device drops the missed time (a resync) and goes on with the next
        // sample: the output stays in one piece, it only takes longer.
        if (stallMs > 0)
        {
            REQUIRE (tap.waitForSamples (beforePlay + 2 * beatSamples));
            tap.stallNextBlock (stallMs);
        }
        // Beats 0..7 (7 * 0.6 s = 4.2 s) and 0.4 s more.
        REQUIRE (tap.waitForSamples (beforePlay + 7 * beatSamples + static_cast<int> (0.4 * sampleRate)));

        // Switching it off during playback silences the click at once.
        offBefore = tap.samplesWritten();
        call (dispatcher, "transport.setMetronome", {{"enabled", false}});
        offAfter = tap.samplesWritten();
        REQUIRE (tap.waitForSamples (offAfter + static_cast<int> (1.5 * sampleRate)));
        call (dispatcher, "transport.stop");
    }
    CAPTURE (device->getResyncCount());             // T-194: printed if a check below fails
    CHECK (project.playback().restartCount() == 0); // one uninterrupted timeline
    CHECK (tap.gapCount() == 0);
    if (stallMs > 0)
        CHECK (device->getResyncCount() >= 1); // the stall was long enough to test this

    const int length = tap.samplesWritten();
    REQUIRE (length > offAfter);
    const auto& captured = tap.buffer();
    const auto onsets = findOnsets (captured.getReadPointer (0), length, 5.0e-4f, 480, 960);

    // The impulse: a single loud sample (the clicks last ~20 ms).
    std::vector<Onset> clicks;
    std::vector<Onset> impulses;
    for (const auto& onset : onsets)
        (onset.loudSamples <= 8 ? impulses : clicks).push_back (onset);
    REQUIRE (impulses.size() == 1);
    const double beatZero = impulses.front().peakIndex - referenceBeat * beatSamples;
    INFO ("beat 0 at captured sample " << beatZero << ", metronome off between samples " << offBefore << " and "
                                       << offAfter);

    // Every click is on a beat (+-1 ms), the beats are consecutive and none is missing until the metronome went off.
    std::vector<long> beats;
    for (const auto& click : clicks)
    {
        const double position = (click.index - beatZero) / beatSamples;
        const auto beat = std::lround (position);
        const double errorSamples = click.index - beatZero - static_cast<double> (beat) * beatSamples;
        INFO ("click at sample " << click.index << " = beat " << position << ", error " << errorSamples
                                 << " samples, peak " << click.peak);
        CHECK (std::abs (errorSamples) <= toleranceSamples);
        CHECK (click.index < offAfter + 2 * device->getCurrentBufferSizeSamples()); // none after switching off
        beats.push_back (beat);
    }
    REQUIRE_FALSE (beats.empty());
    CHECK (beats.front() == 0); // the first downbeat sounds at the start of playback
    for (size_t i = 1; i < beats.size(); ++i)
        CHECK (beats[i] == beats[i - 1] + 1);
    const auto lastBeatBeforeOff = static_cast<long> (std::floor ((offBefore - beatZero) / beatSamples - 0.05));
    CHECK (beats.back() >= lastBeatBeforeOff);
    CHECK (lastBeatBeforeOff >= 7);

    // Downbeats (every 3rd beat in 3/4) get the accented click (Tracktion's big click: peak 0.996 vs 0.772 of the
    // sample); the level follows levelDb (+-1 dB, resampling from 44.1 kHz changes peaks slightly).
    const auto gain = static_cast<float> (std::pow (10.0, levelDb / 20.0));
    for (size_t i = 0; i < clicks.size(); ++i)
    {
        INFO ("beat " << beats[i] << " peak " << clicks[i].peak);
        const float expected = (beats[i] % 3 == 0 ? 0.996f : 0.772f) * gain;
        CHECK (clicks[i].peak == Catch::Approx (expected).epsilon (0.13));
    }
}
