// T-149: hearing and analysing audio files that are not in the project (docs/decisions/T-149.md).
// AC1: a preview is heard at the output, stops on command, on a new preview and on disconnect (the connection itself:
//      RpcServerTests.cpp), and is never recorded or exported.
// AC2: analysing a file gives the same levels as analysing it as a clip, within 0.1 dB.
// AC3: paths outside the sample folders are refused for read-only connections.
// Also: the audio thread's part allocates nothing and fades out without a click; files that do not open; waveforms.

#include "support/AllocationCounter.h"
#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/AudioDeviceSettings.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/PreviewMixer.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/FileReads.h"
#include "vibe/model/Project.h"
#include "vibe/samples/PreviewPlayer.h"
#include "vibe/samples/SampleReading.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <variant>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::AudioDeviceMode;
using vibe::audio::PreviewMixer;
using vibe::audio::PreviewVoice;
using vibe::commands::AccessLevel;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::samples::PreviewPlayer;
using vibe::test::pumpMessageLoop;
using vibe::test::sineBuffer;
using vibe::test::TempDir;
using vibe::test::TestEngine;
using vibe::test::writeWav;
namespace fs = std::filesystem;

namespace
{
constexpr double rate = 48000.0;

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object(),
           AccessLevel access = AccessLevel::full)
{
    const auto result = dispatcher.dispatch (method, params, access);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump().substr (0, 2000));
    REQUIRE (result.ok());
    return result.value();
}

ErrorCode errorOf (CommandDispatcher& dispatcher, std::string_view method, const json& params,
                   AccessLevel access = AccessLevel::full)
{
    const auto result = dispatcher.dispatch (method, params, access);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump().substr (0, 2000));
    REQUIRE_FALSE (result.ok());
    return result.error().code;
}

bool waitFor (const std::function<bool()>& done, double seconds = 10.0)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double> (seconds);
    while (!done())
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        pumpMessageLoop (5);
    }
    return true;
}

/** Keeps the left channel of what the device plays. */
class Tap final : public vibe::audio::OutputTap
{
public:
    Tap (tracktion::Engine& engine, double seconds)
        : samples (static_cast<std::size_t> (seconds * rate))
        , device (*vibe::audio::asNullRealtimeDevice (engine.getDeviceManager().deviceManager.getCurrentAudioDevice()))
    {
        device.setOutputTap (this);
    }
    ~Tap() override { device.setOutputTap (nullptr); }
    Tap (const Tap&) = delete;
    Tap& operator= (const Tap&) = delete;

    void outputBlock (std::int64_t, const float* const* channels, int, int numSamples) noexcept override
    {
        const auto start = count.load();
        const auto todo = std::min (static_cast<std::size_t> (numSamples), samples.size() - start);
        std::copy_n (channels[0], todo, samples.begin() + static_cast<std::ptrdiff_t> (start));
        count.store (start + todo);
        float peak = 0.0f;
        for (int i = 0; i < numSamples; ++i)
            peak = std::max (peak, std::abs (channels[0][i]));
        level.store (peak);
    }

    /** What was kept so far. */
    [[nodiscard]] std::vector<float> heard() const
    {
        return {samples.begin(), samples.begin() + static_cast<std::ptrdiff_t> (count.load())};
    }

    std::atomic<float> level{0.0f};

private:
    std::vector<float> samples;
    std::atomic<std::size_t> count{0};
    vibe::audio::NullRealtimeAudioIODevice& device;
};

float largestStep (const std::vector<float>& samples)
{
    float largest = 0.0f;
    for (std::size_t i = 1; i < samples.size(); ++i)
        largest = std::max (largest, std::abs (samples[i] - samples[i - 1]));
    return largest;
}

/** Tracktion prepares its device and scans for MIDI devices after start-up. */
struct PreviewRig
{
    TestEngine testEngine{AudioDeviceMode::nullRealtime};
    CommandDispatcher dispatcher{testEngine.engine()};

    juce::File sine (const juce::String& name, double seconds, double frequency = 440.0, double sampleRate = rate,
                     int channels = 1)
    {
        const auto file = testEngine.tempDir().file (name);
        REQUIRE (writeWav (file, sineBuffer (seconds, frequency, sampleRate, channels), sampleRate, 32));
        return file;
    }

    json start (const juce::File& file, const json& more = json::object())
    {
        json params{{"filePath", pathOf (file)}};
        params.update (more);
        return call (dispatcher, "samples.startPreview", params);
    }

    [[nodiscard]] bool isPlaying() { return call (dispatcher, "samples.getPreview").contains ("preview"); }

    std::vector<PreviewPlayer::Ended> ended (std::size_t count)
    {
        std::vector<PreviewPlayer::Ended> all;
        REQUIRE (waitFor (
            [&]
            {
                for (const auto& one : dispatcher.context().previewPlayer().takeEnded())
                    all.push_back (one);
                return all.size() >= count;
            }));
        return all;
    }
};
} // namespace

TEST_CASE ("T-149 AC1 a preview is heard at the output, as it is in the file, without a project", "[samples][preview]")
{
    PreviewRig rig;
    const auto file = rig.sine ("tone.wav", 0.5);
    Tap tap (rig.testEngine.engine(), 10.0);
    const auto started = rig.start (file, {{"volumeDb", -6.0}});
    CHECK (started.at ("filePath") == pathOf (file));
    CHECK (started.at ("lengthSeconds").get<double>() == Approx (0.5));
    CHECK (started.at ("volumeDb").get<double>() == Approx (-6.0));

    const auto ended = rig.ended (1);
    CHECK (ended.front().id == started.at ("previewId").get<std::int64_t>());
    CHECK (ended.front().reason == PreviewPlayer::EndReason::finished);
    CHECK_FALSE (rig.isPlaying());
    CHECK (rig.dispatcher.context().project() == nullptr);

    REQUIRE (waitFor ([&] { return tap.level.load() < 1.0e-6f; })); // the last block is in the tap
    const auto heard = tap.heard();
    const auto original = sineBuffer (0.5, 440.0, rate, 1);
    const auto gain = juce::Decibels::decibelsToGain (-6.0f);
    const auto first =
        std::find_if (heard.begin(), heard.end(), [] (float value) { return std::abs (value) > 0.001f; });
    REQUIRE (first != heard.end());
    const auto offset = static_cast<int> (first - heard.begin()) - 1; // sample 0 of the sine is 0
    REQUIRE (offset + original.getNumSamples() <= static_cast<int> (heard.size()));
    float worst = 0.0f;
    for (int i = 0; i < original.getNumSamples(); ++i)
        worst = std::max (worst,
                          std::abs (heard[static_cast<std::size_t> (offset + i)] - gain * original.getSample (0, i)));
    CHECK (worst < 1.0e-5f);
    for (auto i = static_cast<std::size_t> (offset + original.getNumSamples()); i < heard.size(); ++i)
        REQUIRE (juce::exactlyEqual (heard[i], 0.0f));
}

TEST_CASE ("T-149 AC1 a preview stops on command without a click", "[samples][preview]")
{
    PreviewRig rig;
    const auto file = rig.sine ("long.wav", 30.0, 200.0);
    CHECK (call (rig.dispatcher, "samples.stopPreview").at ("stopped") == false);
    Tap tap (rig.testEngine.engine(), 10.0);
    const auto id = rig.start (file).at ("previewId").get<std::int64_t>();
    REQUIRE (waitFor ([&] { return tap.level.load() > 0.4f; }));
    REQUIRE (waitFor (
        [&] {
            return call (rig.dispatcher, "samples.getPreview").at ("preview").at ("positionSeconds").get<double>() >
                   0.1;
        }));

    // A stop that was meant for an earlier preview does nothing.
    CHECK (call (rig.dispatcher, "samples.stopPreview", {{"previewId", id - 1}}).at ("stopped") == false);
    CHECK (rig.isPlaying());
    CHECK (call (rig.dispatcher, "samples.stopPreview", {{"previewId", id}}).at ("stopped") == true);
    CHECK_FALSE (rig.isPlaying());
    const auto ended = rig.ended (1);
    CHECK (ended.front().reason == PreviewPlayer::EndReason::stopped);
    REQUIRE (waitFor ([&] { return juce::exactlyEqual (tap.level.load(), 0.0f); }));

    // Largest step of the sine: 0.5 * 2 pi 200 / 48000 = 0.0131; of the fade: 0.5 / 240 = 0.0021.
    CHECK (largestStep (tap.heard()) < 0.0131f + 0.0021f + 0.0005f);
}

TEST_CASE ("T-149 AC1 a new preview stops the one before; one that cannot start does not", "[samples][preview]")
{
    PreviewRig rig;
    const auto first = rig.sine ("a.wav", 30.0, 200.0);
    const auto second = rig.sine ("b.wav", 30.0, 300.0);
    const auto firstId = rig.start (first).at ("previewId").get<std::int64_t>();

    const auto notAudio = rig.testEngine.tempDir().file ("text.wav");
    REQUIRE (notAudio.replaceWithText ("no audio"));
    CHECK (errorOf (rig.dispatcher, "samples.startPreview", {{"filePath", pathOf (notAudio)}}) ==
           ErrorCode::invalidParams);
    CHECK (errorOf (rig.dispatcher, "samples.startPreview",
                    {{"filePath", pathOf (rig.testEngine.tempDir().file ("missing.wav"))}}) == ErrorCode::notFound);
    CHECK (errorOf (rig.dispatcher, "samples.startPreview", {{"filePath", pathOf (rig.testEngine.tempDir().path())}}) ==
           ErrorCode::invalidParams);
    CHECK (errorOf (rig.dispatcher, "samples.startPreview", {{"filePath", "a.wav"}}) == ErrorCode::invalidParams);
    CHECK (call (rig.dispatcher, "samples.getPreview").at ("preview").at ("previewId") == firstId);

    const auto secondId = rig.start (second).at ("previewId").get<std::int64_t>();
    const auto ended = rig.ended (1);
    REQUIRE (ended.size() == 1);
    CHECK (ended.front().id == firstId);
    CHECK (ended.front().reason == PreviewPlayer::EndReason::replaced);
    const auto now = call (rig.dispatcher, "samples.getPreview").at ("preview");
    CHECK (now.at ("previewId") == secondId);
    CHECK (now.at ("filePath") == pathOf (second));

    // Louder and softer while it plays.
    Tap tap (rig.testEngine.engine(), 1.0);
    REQUIRE (waitFor ([&] { return tap.level.load() > 0.45f && tap.level.load() < 0.55f; }));
    CHECK (call (rig.dispatcher, "samples.setPreviewVolume", {{"volumeDb", -20.0}})
               .at ("preview")
               .at ("volumeDb")
               .get<double>() == Approx (-20.0));
    CHECK (waitFor ([&] { return tap.level.load() < 0.06f && tap.level.load() > 0.04f; }));

    // Only what a client started ends with it (its number is 0 here).
    rig.dispatcher.context().previewPlayer().stopOf (7);
    CHECK (rig.isPlaying());
    rig.dispatcher.context().previewPlayer().stopOf (0);
    CHECK_FALSE (rig.isPlaying());
    CHECK (rig.ended (1).front().reason == PreviewPlayer::EndReason::stopped);
}

TEST_CASE ("T-149 AC1 a preview is never recorded, exported or metered", "[samples][preview][recording]")
{
    // The test device's inputs are silent, so whatever is in the take comes from the output.
    juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir settings;
    TempDir files;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = AudioDeviceMode::test;
    vibe::EngineHost host (options);
    CommandDispatcher dispatcher (host.engine());
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (dispatcher, "track.setInput", {{"trackId", track}, {"audioChannels", json::array ({"Test In 1"})}});
    call (dispatcher, "track.setMonitor", {{"trackId", track}, {"monitor", "in"}});
    call (dispatcher, "track.setArmed", {{"trackId", track}, {"armed", true}});
    pumpMessageLoop (500); // Tracktion's device lists settle; a rebuild would end the take

    const auto file = files.file ("tone.wav");
    REQUIRE (writeWav (file, sineBuffer (30.0, 440.0, rate, 2), rate, 32));
    Tap tap (host.engine(), 1.0);
    call (dispatcher, "samples.startPreview", {{"filePath", pathOf (file)}});
    REQUIRE (waitFor ([&] { return tap.level.load() > 0.4f; }));

    call (dispatcher, "transport.record");
    REQUIRE (waitFor (
        [&]
        {
            const auto recording = call (dispatcher, "transport.get").at ("recording");
            return recording.at ("active") == true && recording.value ("currentBeat", 0.0) > 1.0;
        }));
    CHECK (tap.level.load() > 0.4f); // the transport did not touch it
    const auto meters = call (dispatcher, "mixer.getMeters");
    INFO (meters.dump());
    CHECK (meters.at ("master").at ("peakDb").get<double>() == Approx (-160.0));

    const auto rendered = files.file ("render.wav");
    call (dispatcher, "project.render", {{"path", pathOf (rendered)}, {"start", 0}, {"end", 1}});
    const auto exported = files.file ("export.wav");
    call (dispatcher, "export.audio", {{"path", pathOf (exported)}, {"format", "wav"}, {"start", 0}, {"end", 1}});
    call (dispatcher, "transport.stop");
    CHECK (call (dispatcher, "samples.getPreview").contains ("preview"));

    const auto clips = call (dispatcher, "project.get").at ("tracks").at (0).at ("clips");
    REQUIRE (clips.size() == 1);
    const auto take =
        dispatcher.context().project()->audioRoot().getChildFile (clips.at (0).at ("audioFile").get<std::string>());
    for (const auto& result : {take, rendered, exported})
    {
        const std::atomic<bool> cancel{false};
        const auto peaks = vibe::samples::readFilePeaks ({result, {}}, 1, cancel);
        INFO (result.getFullPathName());
        REQUIRE (std::holds_alternative<vibe::samples::FilePeaks> (peaks));
        const auto& found = std::get<vibe::samples::FilePeaks> (peaks);
        CHECK (found.maxima.at (0).at (0) < 1.0e-6f);
        CHECK (found.minima.at (0).at (0) > -1.0e-6f);
    }
}

TEST_CASE ("T-149 AC1 a preview ends when the audio device changes, and needs one", "[samples][preview]")
{
    {
        PreviewRig rig;
        rig.start (rig.sine ("a.wav", 30.0));
        call (rig.dispatcher, "audio.setDevice", {{"sampleRate", 44100}});
        CHECK (rig.ended (1).front().reason == PreviewPlayer::EndReason::deviceChanged);
        CHECK_FALSE (rig.isPlaying());

        // At the new rate a second lasts a second: 440 Hz have 440 periods.
        Tap tap (rig.testEngine.engine(), 3.0);
        rig.start (rig.sine ("b.wav", 1.0));
        CHECK (rig.ended (1).front().reason == PreviewPlayer::EndReason::finished);
        const auto heard = tap.heard();
        int crossings = 0;
        for (std::size_t i = 1; i < heard.size(); ++i)
            crossings += heard[i - 1] <= 0.0f && heard[i] > 0.0f ? 1 : 0;
        CHECK (std::abs (crossings - 440) <= 1);
    }
    TestEngine silent; // no device
    CommandDispatcher dispatcher (silent.engine());
    const auto file = silent.tempDir().file ("a.wav");
    REQUIRE (writeWav (file, sineBuffer (0.1, 440.0, rate, 1), rate, 32));
    CHECK (errorOf (dispatcher, "samples.startPreview", {{"filePath", pathOf (file)}}) == ErrorCode::notSupported);
}

TEST_CASE ("T-149 a file that does not open holds up neither the engine nor the preview before", "[samples][preview]")
{
    PreviewRig rig;
    struct Gate
    {
        std::mutex mutex;
        std::condition_variable changed;
        bool open = false;
    };
    const auto gate = std::make_shared<Gate>();
    const PreviewPlayer::Opener hanging = [gate]
    {
        std::unique_lock lock (gate->mutex);
        gate->changed.wait (lock, [&] { return gate->open; });
        return std::variant<std::unique_ptr<juce::AudioFormatReader>, vibe::samples::ReadFailure>{
            vibe::samples::ReadFailure{}};
    };
    {
        PreviewPlayer player (rig.testEngine.engine());
        player.openTimeout = std::chrono::milliseconds (100);
        player.shutdownTimeout = std::chrono::milliseconds (100);
        const auto file = rig.sine ("a.wav", 30.0);
        const auto opener = [file] { return vibe::samples::openAudioFile ({file, {}}); };
        REQUIRE (std::holds_alternative<PreviewPlayer::Status> (player.start (file, 0, 0.0, opener, {})));

        int served = 0;
        const auto outcome = player.start (file, 0, 0.0, hanging, [&] { return ++served > 0; });
        REQUIRE (std::holds_alternative<PreviewPlayer::StartProblem> (outcome));
        CHECK (std::get<PreviewPlayer::StartProblem> (outcome) == PreviewPlayer::StartProblem::tooSlow);
        CHECK (served > 5);
        CHECK (player.current().has_value());
        CHECK (player.takeEnded().empty());

        // It is stopped, or its client goes away, while it is being opened: the other preview goes on in the second
        // case.
        const auto isStopped = [] (const auto& result)
        {
            const auto* const problem = std::get_if<PreviewPlayer::StartProblem> (&result);
            return problem != nullptr && *problem == PreviewPlayer::StartProblem::stopped;
        };
        player.openTimeout = std::chrono::seconds (10);
        CHECK (isStopped (player.start (file, 7, 0.0, hanging,
                                        [&]
                                        {
                                            player.stopOf (7);
                                            return true;
                                        })));
        CHECK (player.current().has_value());
        CHECK (player.takeEnded().empty());
        // It opened just before its client went away.
        CHECK (isStopped (player.start (
            file, 7, 0.0,
            [opener]
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (100));
                return opener();
            },
            [&]
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (200));
                player.stopOf (7);
                return true;
            })));
        CHECK (player.current().has_value());
        CHECK (isStopped (player.start (file, 7, 0.0, hanging,
                                        [&]
                                        {
                                            (void)player.stop();
                                            return true;
                                        })));
        CHECK_FALSE (player.current().has_value());
        CHECK_FALSE (player.stop());

        // The engine quits meanwhile.
        const auto givenUp = player.start (file, 0, 0.0, hanging, [] { return false; });
        REQUIRE (std::holds_alternative<PreviewPlayer::StartProblem> (givenUp));
        CHECK (std::get<PreviewPlayer::StartProblem> (givenUp) == PreviewPlayer::StartProblem::givenUp);
    } // the threads that hang are left behind
    {
        const std::lock_guard lock (gate->mutex);
        gate->open = true;
    }
    gate->changed.notify_all();
    pumpMessageLoop (50); // they end while the test still runs
}

TEST_CASE ("T-149 AC1 the audio thread's part of a preview allocates nothing and does not click", "[samples][preview]")
{
    const int outputs = GENERATE (1, 2, 4);
    PreviewMixer mixer;
    vibe::audio::NullRealtimeAudioIODevice device;
    juce::BigInteger stereo;
    stereo.setRange (0, 2, true);
    REQUIRE (device.open ({}, stereo, rate, 256).isEmpty());

    const auto tone = sineBuffer (1.0, 200.0, rate, 2);
    PreviewVoice voice (rate, 48000, 1.0f);
    CHECK (mixer.add (voice) == PreviewMixer::AddResult::noDevice);
    mixer.audioDeviceAboutToStart (&device);
    PreviewVoice wrongRate (44100.0, 1000, 1.0f);
    CHECK (mixer.add (wrongRate) == PreviewMixer::AddResult::noDevice);
    REQUIRE (mixer.add (voice) == PreviewMixer::AddResult::added);

    juce::AudioBuffer<float> block (outputs, 256);
    std::vector<float> heard;
    const auto render = [&] (int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            for (int channel = 0; channel < outputs; ++channel) // JUCE hands over a buffer with old samples
                juce::FloatVectorOperations::fill (block.getWritePointer (channel), 9.0f, 256);
            const juce::AudioIODeviceCallbackContext context;
            {
                const vibe::test::ScopedAllocationCount allocations;
                mixer.audioDeviceIOCallbackWithContext (nullptr, 0, block.getArrayOfWritePointers(), outputs, 256,
                                                        context);
                REQUIRE (allocations.count() == 0);
            }
            heard.insert (heard.end(), block.getReadPointer (0), block.getReadPointer (0) + 256);
            for (int channel = 2; channel < outputs; ++channel)
                REQUIRE (juce::exactlyEqual (block.getMagnitude (channel, 0, 256), 0.0f));
        }
    };
    render (2); // nothing there yet: silence, not an end
    CHECK (voice.ended() == PreviewVoice::End::none);
    CHECK (juce::exactlyEqual (*std::max_element (heard.begin(), heard.end()), 0.0f));
    voice.write (tone.getReadPointer (0), tone.getReadPointer (1), 48000);
    render (20);
    CHECK (voice.playedFrames() == 20 * 256);
    CHECK (*std::max_element (heard.begin(), heard.end()) == Approx (0.5f).margin (0.001));
    voice.setGain (0.2f);
    render (20);
    voice.stop();
    render (2);
    CHECK (voice.ended() == PreviewVoice::End::stopped);
    CHECK_FALSE (mixer.holds (voice));
    CHECK (juce::exactlyEqual (heard.back(), 0.0f));
    CHECK (largestStep (heard) < 0.0131f + 0.0021f + 0.0005f);

    // All slots at once; then the device stops.
    std::vector<std::unique_ptr<PreviewVoice>> voices;
    for (int i = 0; i < 9; ++i)
    {
        voices.push_back (std::make_unique<PreviewVoice> (rate, 1000, 1.0f));
        CHECK (mixer.add (*voices.back()) == (i < 8 ? PreviewMixer::AddResult::added : PreviewMixer::AddResult::full));
    }
    mixer.audioDeviceStopped();
    CHECK (mixer.isEmpty());
    CHECK (voices.front()->ended() == PreviewVoice::End::deviceChanged);
}

//==============================================================================
namespace
{
/** Music-like: a chord, hits with much treble, and channels that differ. */
juce::AudioBuffer<float> testSignal (double seconds, double sampleRate, int channels)
{
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (seconds * sampleRate));
    juce::Random random (149);
    float smooth = 0.0f;
    for (int i = 0; i < buffer.getNumSamples(); ++i)
    {
        const auto t = i / sampleRate;
        smooth += 0.4f * (random.nextFloat() * 2.0f - 1.0f - smooth);
        const auto hit = std::exp (-20.0 * std::fmod (t, 0.5));
        for (int channel = 0; channel < channels; ++channel)
        {
            const auto side = channel == 0 ? 1.0 : 0.6;
            const auto tones = std::sin (juce::MathConstants<double>::twoPi * 110.0 * t) +
                               side * std::sin (juce::MathConstants<double>::twoPi * 554.4 * t) +
                               0.5 * std::sin (juce::MathConstants<double>::twoPi * 3520.0 * t + channel);
            buffer.setSample (channel, i, static_cast<float> (0.2 * tones + 0.35 * hit * static_cast<double> (smooth)));
        }
    }
    return buffer;
}

/** `peakLimit`: for peaks and crest factors; 0.1 dB for all else. */
void checkSameLevels (const json& file, const json& clip, double peakLimit = 0.1)
{
    const auto limitOf = [peakLimit] (std::string_view name)
    { return name.find ("eak") != std::string_view::npos || name == "crestFactorDb" ? peakLimit : 0.1; };
    INFO ("file " << file.dump() << "\nclip " << clip.dump());
    for (const auto* const name : {"integratedLufs", "maxShortTermLufs", "maxMomentaryLufs", "loudnessRangeLu",
                                   "samplePeakDb", "truePeakDb", "crestFactorDb"})
    {
        INFO (name);
        CHECK (std::abs (file.at (name).get<double>() - clip.at (name).get<double>()) <= limitOf (name));
    }
    CHECK (std::abs (file.at ("correlation").get<double>() - clip.at ("correlation").get<double>()) < 0.001);
    REQUIRE (file.at ("channels").size() == clip.at ("channels").size());
    for (std::size_t i = 0; i < file.at ("channels").size(); ++i)
        for (const auto& [name, value] : file.at ("channels").at (i).items())
            CHECK (std::abs (value.get<double>() - clip.at ("channels").at (i).at (name).get<double>()) <=
                   limitOf (name));
}

void checkSameBands (const json& file, const json& clip, double limit = 0.1)
{
    const auto& bands = clip.at ("spectrum").at ("bands");
    for (std::size_t i = 0; i < bands.size(); ++i)
        CHECK (std::abs (file.at ("spectrum").at ("bands").at (i).at ("powerDb").get<double>() -
                         bands.at (i).at ("powerDb").get<double>()) <= limit);
}
} // namespace

TEST_CASE ("T-149 AC2 a file has the same levels as a clip that plays it", "[samples][analysis]")
{
    struct Case
    {
        double sampleRate;
        int channels;
        bool flac;
    };
    const auto kind = GENERATE (Case{48000.0, 2, false}, Case{44100.0, 1, false}, Case{44100.0, 2, true},
                                Case{96000.0, 2, false}, Case{22050.0, 1, false});
    CAPTURE (kind.sampleRate, kind.channels, kind.flac);

    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto signal = testSignal (6.0, kind.sampleRate, kind.channels);
    const auto file = testEngine.tempDir().file (kind.flac ? "signal.flac" : "signal.wav");
    juce::FlacAudioFormat flac;
    REQUIRE ((kind.flac ? vibe::test::writeAudioFile (flac, file, signal, kind.sampleRate)
                        : writeWav (file, signal, kind.sampleRate, 24)));

    const auto ofFile = call (dispatcher, "analysis.analyzeFile", {{"filePath", pathOf (file)}}); // without a project
    CHECK (ofFile.at ("file").at ("channels") == kind.channels);
    CHECK (ofFile.at ("file").at ("sampleRate").get<double>() == Approx (kind.sampleRate));
    CHECK (ofFile.at ("endSeconds").get<double>() == Approx (6.0));

    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (file)}, {"start", 0}});
    const json target{{"target", "tracks"}, {"trackIds", {track}}};
    const auto ofClip = call (dispatcher, "analysis.analyze", target);
    checkSameLevels (ofFile.at ("levels"), ofClip.at ("levels"));
    checkSameBands (ofFile, ofClip);
    CHECK (ofFile.at ("description").get<std::string>().rfind (ofClip.at ("description").get<std::string>(), 0) == 0);

    // A part: 1.5 to 4 s are beats 3 to 8 at 120 BPM.
    auto part = target;
    part.update ({{"start", 3}, {"end", 8}});
    const auto partOfFile = call (dispatcher, "analysis.analyzeFile",
                                  {{"filePath", pathOf (file)}, {"startSeconds", 1.5}, {"endSeconds", 4.0}});
    checkSameLevels (partOfFile.at ("levels"), call (dispatcher, "analysis.analyze", part).at ("levels"));

    // Elsewhere in the song, on and off the beat and the blocks of a render. Files at 48 kHz are the same everywhere.
    // Others are resampled in blocks whose edges fall elsewhere in the file then (T-149-2), so two clips of one file
    // differ from each other: hardly in loudness, but in peaks and quiet bands.
    const bool sameRate = juce::exactlyEqual (kind.sampleRate, 48000.0);
    for (const double start : {13.0, 40.0, 57.123, 301.77})
    {
        CAPTURE (start);
        call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (file)}, {"start", start}});
        auto there = target;
        there.update ({{"start", start}, {"end", start + 12.0}});
        const auto ofOther = call (dispatcher, "analysis.analyze", there);
        checkSameLevels (ofFile.at ("levels"), ofOther.at ("levels"), sameRate ? 0.01 : 0.4);
        checkSameBands (ofFile, ofOther, sameRate ? 0.01 : 0.4);
    }
}

TEST_CASE ("T-149 analysis.analyzeFile: spectrogram, range and errors", "[samples][analysis]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto file = testEngine.tempDir().file ("a.wav");
    REQUIRE (writeWav (file, sineBuffer (3.0, 442.0, rate, 1), rate, 32));
    const auto path = pathOf (file);
    const auto result = call (dispatcher, "analysis.analyzeFile",
                              {{"filePath", path}, {"spectrogram", {{"width", 256}, {"height", 128}}}});
    CHECK (juce::File (juce::String::fromUTF8 (result.at ("spectrogram").at ("path").get<std::string>().c_str()))
               .existsAsFile());
    CHECK (result.at ("pitch").at ("note") == "A4");
    CHECK (result.at ("pitch").at ("cents").get<double>() == Approx (7.9).margin (1.0));
    CHECK (result.at ("description").get<std::string>().find ("Pitch: A4") != std::string::npos);
    CHECK_FALSE (result.contains ("tempo"));

    const auto fails = [&] (const json& more)
    {
        json params{{"filePath", path}};
        params.update (more);
        return errorOf (dispatcher, "analysis.analyzeFile", params);
    };
    CHECK (fails ({{"startSeconds", 3.0}}) == ErrorCode::invalidParams);
    CHECK (fails ({{"startSeconds", 2.0}, {"endSeconds", 2.0}}) == ErrorCode::invalidParams);
    CHECK (fails ({{"filePath", path + "x"}}) == ErrorCode::notFound);
    CHECK (fails ({{"filePath", "a.wav"}}) == ErrorCode::invalidParams);
    CHECK (call (dispatcher, "analysis.analyzeFile", {{"filePath", path}, {"endSeconds", 99.0}})
               .at ("endSeconds")
               .get<double>() == Approx (3.0));

    // Longer than an analysis may be: in parts only. (8 kHz keeps the file small.)
    const auto longFile = testEngine.tempDir().file ("long.wav");
    REQUIRE (writeWav (longFile, sineBuffer (302.0, 440.0, 8000.0, 1), 8000.0, 16));
    CHECK (fails ({{"filePath", pathOf (longFile)}}) == ErrorCode::invalidParams);
    CHECK (call (dispatcher, "analysis.analyzeFile",
                 {{"filePath", pathOf (longFile)}, {"startSeconds", 299.0}, {"endSeconds", 301.0}})
               .at ("levels")
               .at ("samplePeakDb")
               .get<double>() == Approx (-6.02).margin (0.5));
}

//==============================================================================
TEST_CASE ("T-149 AC3 paths outside the sample folders are refused for read-only connections", "[samples][access]")
{
    PreviewRig rig;
    auto& dispatcher = rig.dispatcher;
    TempDir outside;
    TempDir library;
    const auto kicks = library.file ("kicks");
    const auto secrets = library.file ("kicks2"); // begins with the name of the sample folder
    REQUIRE (kicks.createDirectory().wasOk());
    REQUIRE (secrets.createDirectory().wasOk());
    const auto tone = sineBuffer (0.2, 440.0, rate, 1);
    const auto inside = kicks.getChildFile ("kick.wav");
    for (const auto& file : {inside, outside.file ("private.wav"), secrets.getChildFile ("private.wav")})
        REQUIRE (writeWav (file, tone, rate, 32));
    call (dispatcher, "samples.addFolder", {{"path", pathOf (kicks)}});

    const auto method =
        GENERATE (as<std::string>{}, "samples.startPreview", "samples.getPeaks", "analysis.analyzeFile");
    CAPTURE (method);
    const auto refused = [&] (const std::string& path)
    {
        INFO (path);
        CHECK (errorOf (dispatcher, method, {{"filePath", path}}, AccessLevel::read) == ErrorCode::permissionDenied);
    };
    const auto kicksPath = pathOf (kicks);
    const auto separator = juce::String (juce::File::getSeparatorString()).toStdString();

    call (dispatcher, method, {{"filePath", pathOf (inside)}}, AccessLevel::read);
    refused (pathOf (outside.file ("private.wav")));
    refused (pathOf (outside.file ("missing.wav"))); // the same answer, so it does not tell what exists
    refused (pathOf (secrets.getChildFile ("private.wav")));
    refused (kicksPath + "2");
    for (const auto& dots : {separator + ".." + separator + "kicks2" + separator + "private.wav",
                             separator + "." + separator + "kick.wav"})
        CHECK (errorOf (dispatcher, method, {{"filePath", kicksPath + dots}}, AccessLevel::read) ==
               ErrorCode::invalidParams);
    CHECK (errorOf (dispatcher, method, {{"filePath", pathOf (kicks.getChildFile ("missing.wav"))}},
                    AccessLevel::read) == ErrorCode::notFound);

    // Links: of a file, of a folder, and one inside the folder. Windows may not allow to make them.
    const auto link = [] (const juce::File& at, const juce::File& to, bool folder)
    {
        std::error_code error;
        const fs::path from (at.getFullPathName().toStdString()), target (to.getFullPathName().toStdString());
        if (folder)
            fs::create_directory_symlink (target, from, error);
        else
            fs::create_symlink (target, from, error);
        return !error;
    };
    if (link (kicks.getChildFile ("file link.wav"), outside.file ("private.wav"), false) &&
        link (kicks.getChildFile ("folder link"), outside.path(), true) &&
        link (kicks.getChildFile ("own link.wav"), inside, false) && link (library.file ("linked"), kicks, true))
    {
        refused (pathOf (kicks.getChildFile ("file link.wav")));
        refused (pathOf (kicks.getChildFile ("folder link").getChildFile ("private.wav")));
        refused (pathOf (kicks.getChildFile ("folder link").getChildFile ("missing.wav")));
        // The same answer whether or not the target is there.
        for (const bool exists : {false, true, false})
        {
            CAPTURE (exists);
            const auto target = outside.file ("later");
            const auto folderLink = kicks.getChildFile ("later folder");
            const auto fileLink = kicks.getChildFile ("later.wav");
            if (!fileLink.isSymbolicLink())
                REQUIRE ((link (fileLink, target.getChildFile ("a.wav"), false) && link (folderLink, target, true)));
            if (exists)
            {
                REQUIRE (target.createDirectory().wasOk());
                REQUIRE (writeWav (target.getChildFile ("a.wav"), tone, rate, 32));
            }
            else
            {
                target.deleteRecursively();
            }
            refused (pathOf (fileLink));
            refused (pathOf (folderLink.getChildFile ("a.wav")));
        }
        call (dispatcher, method, {{"filePath", pathOf (kicks.getChildFile ("own link.wav"))}}, AccessLevel::read);
        // A sample folder may be a link itself.
        call (dispatcher, "samples.addFolder", {{"path", pathOf (library.file ("linked"))}});
        call (dispatcher, method, {{"filePath", pathOf (library.file ("linked").getChildFile ("kick.wav"))}},
              AccessLevel::read);
        // With full access links and other folders are fine.
        call (dispatcher, method, {{"filePath", pathOf (kicks.getChildFile ("file link.wav"))}});
    }
    call (dispatcher, method, {{"filePath", pathOf (outside.file ("private.wav"))}});

    // The access of a command does not stay for the next one.
    CHECK (dispatcher.context().accessLevel() == AccessLevel::full);
    call (dispatcher, "samples.removeFolder", {{"path", kicksPath}});
}

//==============================================================================
TEST_CASE ("T-149 samples.getPeaks returns the waveform of a file", "[samples]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    // Every quarter has its own level, and the right side is upside down.
    juce::AudioBuffer<float> steps (2, 100'000);
    for (int i = 0; i < steps.getNumSamples(); ++i)
    {
        const auto level = 0.2f * static_cast<float> (1 + i / 25'000);
        steps.setSample (0, i, i % 2 == 0 ? level : 0.0f);
        steps.setSample (1, i, i % 2 == 0 ? -level : 0.0f);
    }
    const auto file = testEngine.tempDir().file ("steps.wav");
    REQUIRE (writeWav (file, steps, rate, 32));
    const auto peaks = call (dispatcher, "samples.getPeaks", {{"filePath", pathOf (file)}, {"points", 4}});
    CHECK (peaks.at ("lengthSeconds").get<double>() == Approx (100'000 / rate));
    CHECK (peaks.at ("points") == 4);
    REQUIRE (peaks.at ("channels").size() == 2);
    for (std::size_t i = 0; i < 4; ++i)
    {
        const auto level = 0.2 * static_cast<double> (i + 1);
        CHECK (peaks.at ("channels").at (0).at ("max").at (i).get<double>() == Approx (level));
        CHECK (peaks.at ("channels").at (0).at ("min").at (i).get<double>() == Approx (0.0));
        CHECK (peaks.at ("channels").at (1).at ("max").at (i).get<double>() == Approx (0.0));
        CHECK (peaks.at ("channels").at (1).at ("min").at (i).get<double>() == Approx (-level));
    }

    // More points than samples: every point has one.
    const auto tiny = testEngine.tempDir().file ("tiny.wav");
    juce::AudioBuffer<float> three (1, 3);
    for (int i = 0; i < 3; ++i)
        three.setSample (0, i, 0.25f * static_cast<float> (i + 1));
    REQUIRE (writeWav (tiny, three, rate, 32));
    const auto few = call (dispatcher, "samples.getPeaks", {{"filePath", pathOf (tiny)}, {"points", 6}});
    CHECK (few.at ("channels").at (0).at ("max") == json{0.25, 0.25, 0.5, 0.5, 0.75, 0.75});
    CHECK (call (dispatcher, "samples.getPeaks", {{"filePath", pathOf (tiny)}}).at ("points") == 256);
    CHECK (errorOf (dispatcher, "samples.getPeaks", {{"filePath", pathOf (tiny) + "x"}}) == ErrorCode::notFound);
}

TEST_CASE ("T-149 files that do not answer hold up only a limited number of threads", "[samples]")
{
    using vibe::commands::CommandResult;
    using vibe::commands::FileReads;
    juce::ScopedJuceInitialiser_GUI juceInit;
    const auto drive = std::make_shared<std::atomic<bool>> (false); // answers
    const auto threads = std::make_shared<std::atomic<int>> (0);
    const FileReads::Work hanging = [drive, threads] (const std::atomic<bool>&)
    {
        ++*threads;
        while (!drive->load())
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        --*threads;
        return CommandResult::success ({});
    };
    std::vector<CommandResult> results;
    const auto keep = [&] (CommandResult result) { results.push_back (std::move (result)); };
    {
        FileReads reads;
        reads.timeLimit = std::chrono::milliseconds (20);
        const auto count = FileReads::maxAbandoned + 20;
        for (std::size_t i = 0; i < count; ++i)
            reads.start (1, hanging, keep);
        REQUIRE (waitFor ([&] { return results.size() == count; }));
        CHECK (reads.abandoned() >= FileReads::maxAbandoned);
        CHECK (static_cast<std::size_t> (threads->load()) < FileReads::maxAbandoned + FileReads::maxRunning);
        // The last reads that had a turn may end after the others were refused.
        const auto withCode = [&results] (ErrorCode code)
        {
            return static_cast<std::size_t> (std::count_if (results.begin(), results.end(), [code] (const auto& result)
                                                            { return result.error().code == code; }));
        };
        CHECK (results.front().error().code == ErrorCode::ioError);
        CHECK (withCode (ErrorCode::ioError) >= FileReads::maxAbandoned);
        CHECK (withCode (ErrorCode::ioError) < FileReads::maxAbandoned + FileReads::maxRunning);
        CHECK (withCode (ErrorCode::ioError) + withCode (ErrorCode::limitExceeded) == count);

        // Once the drive answers, files can be read again.
        drive->store (true);
        REQUIRE (waitFor ([&] { return reads.abandoned() == 0; }));
        reads.timeLimit = std::chrono::seconds (10);
        reads.start (1, hanging, keep);
        REQUIRE (waitFor ([&] { return results.size() == count + 1; }));
        CHECK (results.back().ok());

        // A client that is gone gets nothing; its reads leave room for others.
        const auto cancelled = std::make_shared<std::atomic<int>> (0);
        for (int i = 0; i < 5; ++i)
            reads.start (
                1,
                [cancelled] (const std::atomic<bool>& cancel)
                {
                    while (!cancel)
                        std::this_thread::sleep_for (std::chrono::milliseconds (1));
                    ++*cancelled;
                    return CommandResult::success ({});
                },
                keep);
        reads.start (2, hanging, keep);
        pumpMessageLoop (50);
        CHECK (results.size() == count + 1);
        reads.cancel (1);
        REQUIRE (waitFor ([&] { return results.size() == count + 2; }));
        CHECK (waitFor ([&] { return cancelled->load() == static_cast<int> (FileReads::maxRunning); }));
        CHECK (waitFor ([&] { return reads.abandoned() == 0; }));

        drive->store (false);
        reads.start (1, hanging, keep);
        REQUIRE (waitFor ([&] { return threads->load() == 1; }));
    } // quits meanwhile: the thread is left behind
    CHECK (threads->load() == 1);
    drive->store (true);
    CHECK (waitFor ([&] { return threads->load() == 0; }));
}

TEST_CASE ("T-149 MP3 files of the sample folders can be heard and analysed", "[samples][analysis]")
{
    TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto wav = testEngine.tempDir().file ("a.wav");
    REQUIRE (writeWav (wav, sineBuffer (2.0, 440.0, 44100.0, 2), 44100.0, 16));
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (wav)}, {"start", 0}});
    const auto mp3 = testEngine.tempDir().file ("a.mp3");
    call (dispatcher, "export.audio", {{"path", pathOf (mp3)}, {"format", "mp3"}});
    const auto result = call (dispatcher, "analysis.analyzeFile", {{"filePath", pathOf (mp3)}});
    CHECK (result.at ("pitch").at ("note") == "A4");
    CHECK (result.at ("levels").at ("maxMomentaryLufs").get<double>() < -3.0);
    CHECK (call (dispatcher, "samples.getPeaks", {{"filePath", pathOf (mp3)}, {"points", 2}}).at ("channels").size() ==
           2);
}

TEST_CASE ("T-149 AC1 a preview of a file with another sample rate is resampled cleanly", "[samples][preview]")
{
    const auto fileRate = GENERATE (22050.0, 44100.0, 48000.0, 96000.0);
    CAPTURE (fileRate);
    TempDir files;
    const auto file = files.file ("sine.wav");
    REQUIRE (writeWav (file, sineBuffer (2.0, 500.0, fileRate, 1), fileRate, 32));
    auto opened = vibe::samples::openAudioFile ({file, {}});
    REQUIRE (std::holds_alternative<std::unique_ptr<juce::AudioFormatReader>> (opened));
    vibe::samples::StereoReader reader (std::move (std::get<std::unique_ptr<juce::AudioFormatReader>> (opened)), rate,
                                        vibe::samples::StereoReader::Resampling::continuous);
    std::vector<float> left (100'000), right (100'000);
    CHECK (reader.read (left.data(), right.data(), 777) == 777); // in pieces of any size
    CHECK (reader.read (left.data() + 777, right.data() + 777, 99'223) == 96'000 - 777);
    CHECK (left == right);

    // The sine that fits best; what is left is distortion.
    const auto phase = [] (std::size_t i)
    { return juce::MathConstants<double>::twoPi * 500.0 * static_cast<double> (i) / rate; };
    constexpr std::size_t count = 95'990; // without the edge at the end
    double inPhase = 0.0, quadrature = 0.0;
    for (std::size_t i = 0; i < count; ++i)
    {
        inPhase += static_cast<double> (left[i]) * std::sin (phase (i)) * 2.0 / count;
        quadrature += static_cast<double> (left[i]) * std::cos (phase (i)) * 2.0 / count;
    }
    CHECK (inPhase == Approx (0.5).margin (0.002));
    CHECK (std::abs (quadrature / inPhase) < phase (1)); // less than one frame early or late
    double error = 0.0;
    for (std::size_t i = 0; i < count; ++i)
        error += std::pow (left[i] - inPhase * std::sin (phase (i)) - quadrature * std::cos (phase (i)), 2.0);
    CAPTURE (juce::Decibels::gainToDecibels (std::sqrt (error / count) / 0.3536));
    CHECK (std::sqrt (error / count) < 0.0005 * 0.3536);
}
