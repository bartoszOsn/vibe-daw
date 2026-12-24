// T-193: the start of playback. A clip whose audio file Tracktion has not read before sounds from its first sample, and
// no audio block is played twice.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/CompressedAudio.h"
#include "vibe/model/Project.h"
#include "vibe/model/Transport.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double sampleRate = 48000.0;
constexpr int samplesPerBeat = 24000; // 120 BPM

/** Keeps the device output from the first sound after a silent block (the end of an earlier playback is not kept).
 * Audio thread: no allocation, locks or I/O. */
class StartCapture final : public vibe::audio::OutputTap
{
public:
    explicit StartCapture (int length)
        : samples (2, length)
    {
        samples.clear();
    }

    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        const int start = written.load (std::memory_order_relaxed);
        int from = 0;
        if (start == 0)
        {
            while (from < numSamples && std::abs (channels[0][from]) <= 0.0f)
                ++from;
            if (from == numSamples)
                heardSilence.store (true, std::memory_order_release);
            if (!heardSilence.load (std::memory_order_relaxed))
                return;
        }
        const int todo = std::min (numSamples - from, samples.getNumSamples() - start);
        if (todo <= 0)
            return;
        for (int ch = 0; ch < std::min (numChannels, 2); ++ch)
            std::memcpy (samples.getWritePointer (ch, start), channels[ch] + from,
                         sizeof (float) * static_cast<size_t> (todo));
        written.store (start + todo, std::memory_order_release);
    }

    [[nodiscard]] bool isReady() const noexcept { return heardSilence.load (std::memory_order_acquire); }
    [[nodiscard]] bool isFull() const noexcept
    {
        return written.load (std::memory_order_acquire) == samples.getNumSamples();
    }
    [[nodiscard]] const juce::AudioBuffer<float>& buffer() const noexcept { return samples; }

private:
    juce::AudioBuffer<float> samples;
    std::atomic<int> written{0};
    std::atomic<bool> heardSilence{false};
};

/** Noise that is never silent, so a lost, repeated or moved sample is always seen. */
juce::AudioBuffer<float> noise (int channels, double seconds, int seed)
{
    juce::Random random (seed);
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (seconds * sampleRate));
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample (ch, i, (random.nextBool() ? 1.0f : -1.0f) * (0.05f + 0.3f * random.nextFloat()));
    return buffer;
}

struct Rig
{
    explicit Rig (int bufferSize = 256)
        : host (options (settings, bufferSize))
        , dispatcher (host.engine())
    {
        REQUIRE (host.audioDeviceError().empty());
        // As in the running engine, Tracktion knows its output before the first command: without it, a graph is empty.
        // Its first scan for MIDI devices (5 ms after the engine start) restarts playback, so it must be over too.
        host.engine().getDeviceManager().dispatchPendingUpdates();
        pumpMessageLoop (100);
        run ("project.new");
    }

    static vibe::EngineHostOptions options (const vibe::test::TempDir& settingsDir, int bufferSize)
    {
        vibe::EngineHostOptions result;
        result.applicationName = "VibeDAWTests";
        result.settingsDirectory = settingsDir.path();
        result.audioDevice = vibe::AudioDeviceMode::nullRealtime;
        result.sampleRate = sampleRate;
        result.bufferSize = bufferSize;
        return result;
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump().substr (0, 2000));
        REQUIRE (result.ok());
        return result.value();
    }

    juce::File write (const juce::AudioBuffer<float>& audio, const std::string& format)
    {
        const auto path = files.file ("Source" + juce::String (++fileCount) + "." + juce::String (format));
        juce::FlacAudioFormat flac;
        juce::WavAudioFormat wav;
        auto& audioFormat = format == "flac" ? static_cast<juce::AudioFormat&> (flac) : wav;
        REQUIRE (vibe::test::writeAudioFile (audioFormat, path, audio, sampleRate));
        return path;
    }

    std::string audioTrack()
    {
        return run ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    }

    std::string import (const std::string& track, const juce::File& file, double start)
    {
        return run ("clip.importAudio",
                    {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
            .at ("clip")
            .at ("id")
            .get<std::string>();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    vibe::audio::NullRealtimeAudioIODevice& device()
    {
        auto* device =
            vibe::audio::asNullRealtimeDevice (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice());
        REQUIRE (device != nullptr);
        return *device;
    }

    std::vector<tracktion::WaveAudioClip*> audioClips()
    {
        std::vector<tracktion::WaveAudioClip*> clips;
        for (auto* track : tracktion::getAudioTracks (edit()))
            for (auto* clip : track->getClips())
                if (auto* wave = dynamic_cast<tracktion::WaveAudioClip*> (clip))
                    clips.push_back (wave);
        return clips;
    }

    /** Clips whose WAV file Tracktion has not opened: the audio thread would play silence. */
    int closedFiles()
    {
        const auto clips = audioClips();
        return static_cast<int> (std::count_if (
            clips.begin(), clips.end(), [&] (tracktion::WaveAudioClip* clip)
            { return !host.engine().getAudioFileManager().cache.hasMappedReader (clip->getPlaybackFile(), 0); }));
    }

    /** What the device plays from the first sound after `start` on. */
    juce::AudioBuffer<float> captureStart (int length, const std::function<void()>& start)
    {
        StartCapture capture (length);
        device().setOutputTap (&capture);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (20);
        while (!capture.isReady() && std::chrono::steady_clock::now() < deadline)
            pumpMessageLoop (1);
        start();
        while (!capture.isFull() && std::chrono::steady_clock::now() < deadline)
            pumpMessageLoop (5);
        device().setOutputTap (nullptr);
        run ("transport.stop");
        REQUIRE (capture.isFull());
        return capture.buffer();
    }

    juce::AudioBuffer<float> render (int firstSample, int length)
    {
        const auto file = files.file ("render.wav");
        vibe::RenderOptions renderOptions;
        renderOptions.sampleRate = sampleRate;
        renderOptions.blockSize = 256;
        renderOptions.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(),
                                          tracktion::TimePosition::fromSamples (firstSample + length, sampleRate));
        const auto result = vibe::renderToWav (*dispatcher.context().project(), range, file, renderOptions);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, length);
        REQUIRE (reader->read (&buffer, 0, length, firstSample, true, true));
        return buffer;
    }

    juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::test::TempDir files;
    int fileCount = 0;
    vibe::EngineHost host;
    vibe::commands::CommandDispatcher dispatcher;
};

double millisecondsSince (std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
}

/** How many samples of the start of `expected` are missing from `actual`, measured behind the fade that follows a gap;
    -1 if they have nothing in common. */
int samplesLost (const juce::AudioBuffer<float>& actual, const juce::AudioBuffer<float>& expected)
{
    constexpr int fade = 64;
    constexpr int compared = 64;
    for (int lost = 0; lost + fade + compared <= expected.getNumSamples(); ++lost)
    {
        bool same = true;
        for (int i = 0; i < compared && same; ++i)
            same = std::abs (actual.getSample (0, fade + i) - expected.getSample (0, lost + fade + i)) < 1.0e-4f;
        if (same)
            return lost;
    }
    return -1;
}

void checkSame (const juce::AudioBuffer<float>& actual, const juce::AudioBuffer<float>& expected)
{
    CHECK (samplesLost (actual, expected) == 0);
    REQUIRE (actual.getNumSamples() == expected.getNumSamples());
    int different = 0;
    int firstDifferent = -1;
    int lastDifferent = -1;
    for (int i = 0; i < actual.getNumSamples(); ++i)
        if (std::abs (actual.getSample (0, i) - expected.getSample (0, i)) > 1.0e-4f ||
            std::abs (actual.getSample (1, i) - expected.getSample (1, i)) > 1.0e-4f)
        {
            ++different;
            firstDifferent = firstDifferent < 0 ? i : firstDifferent;
            lastDifferent = i;
        }
    CAPTURE (firstDifferent, lastDifferent);
    CHECK (different == 0);
}
} // namespace

TEST_CASE ("T-193 AC1 the first playback after an import equals the offline render from the first sample",
           "[playback-start][realtime]")
{
    const std::string format = GENERATE ("wav", "flac");
    const auto channels = GENERATE (1, 2);
    CAPTURE (format, channels);
    Rig rig;
    // Unfixed, Tracktion's thread that opens files wins now and then: several files, each played for the first time.
    for (int i = 0; i < 6; ++i)
    {
        CAPTURE (i);
        rig.run ("project.new");
        rig.import (rig.audioTrack(), rig.write (noise (channels, 1.0, 10 * i + channels), format), 0.0);
        const auto played = rig.captureStart (9600, [&] { rig.run ("transport.play"); });
        checkSame (played, rig.render (0, 9600));
    }
}

TEST_CASE (
    "T-193 AC1 the first playback after opening a project, switching a version and undo equals the offline render",
    "[playback-start][realtime]")
{
    const std::string format = GENERATE ("wav", "flac");
    const std::string change = GENERATE ("open", "version", "undo");
    CAPTURE (format, change);
    Rig rig;
    for (int i = 0; i < 4; ++i)
    {
        CAPTURE (i);
        rig.run ("project.new");
        const auto track = rig.audioTrack();
        const auto clip = rig.import (track, rig.write (noise (2, 1.0, i), format), 0.0);
        if (change == "undo")
        {
            rig.run ("clip.delete", {{"clipId", clip}});
            rig.run ("edit.undo");
        }
        else
        {
            const auto path = rig.files.file ("Project" + juce::String (i) + ".vibe").getFullPathName().toStdString();
            rig.run ("project.save", {{"path", path}});
            if (change == "version")
            {
                const auto id = rig.run ("version.save", {{"name", "with clip"}}).at ("version").at ("id");
                rig.run ("clip.delete", {{"clipId", clip}});
                rig.run ("version.switch", {{"id", id}});
            }
            else
            {
                rig.run ("project.new");
                rig.run ("project.open", {{"path", path}});
            }
        }
        const auto played = rig.captureStart (9600, [&] { rig.run ("transport.play"); });
        checkSame (played, rig.render (0, 9600));
    }
}

TEST_CASE ("T-193 AC1 files of clips that appear while the project plays are open before the playhead can reach them",
           "[playback-start][realtime]")
{
    Rig rig;
    const auto track = rig.audioTrack();
    rig.import (track, rig.write (noise (1, 1.0, 1), "wav"), 0.0);
    rig.run ("transport.play");
    for (int i = 1; i <= 6; ++i)
    {
        CAPTURE (i);
        rig.import (track, rig.write (noise (1, 1.0, 100 + i), "wav"), 100.0 * i);
        CHECK (rig.closedFiles() == 0); // at once: no time for Tracktion's own thread
    }
    rig.run ("transport.stop");
}

TEST_CASE ("T-193 AC1 a looped clip in the middle of a beat grid starts with its first samples",
           "[playback-start][realtime]")
{
    Rig rig;
    for (int i = 0; i < 4; ++i)
    {
        CAPTURE (i);
        rig.run ("project.new");
        const auto clip = rig.import (rig.audioTrack(), rig.write (noise (2, 1.0, i), "wav"), 2.0);
        rig.run ("clip.setLoop", {{"clipId", clip}, {"enabled", true}, {"loopStart", 0.5}, {"loopLength", 0.25}});
        rig.run ("clip.resize", {{"clipId", clip}, {"length", 4.0}});
        rig.run ("transport.setPosition", {{"position", 2.0}});
        const auto played = rig.captureStart (14400, [&] { rig.run ("transport.play"); });
        checkSame (played, rig.render (2 * samplesPerBeat, 14400));
    }
}

TEST_CASE ("T-193 AC2 playback of 100 clips starts with all their files open", "[playback-start][realtime]")
{
    Rig rig;
    for (int i = 0; i < 100; ++i)
        rig.import (rig.audioTrack(), rig.write (noise (2, 0.2, i), "wav"), 0.0);
    const auto start = std::chrono::steady_clock::now();
    rig.run ("transport.play");
    const auto total = millisecondsSince (start);
    CHECK (rig.closedFiles() == 0);

    // What opening the files costs: the same calls as in the graph, for files that are not open.
    rig.run ("transport.stop");
    auto& files = rig.host.engine().getAudioFileManager();
    std::vector<tracktion::AudioFile> closed;
    for (int i = 0; i < 100; ++i)
        closed.emplace_back (rig.host.engine(), rig.write (noise (2, 0.2, 1000 + i), "wav"));
    for (const auto& file : closed)
        REQUIRE (file.getInfo().wasParsedOk);
    std::vector<tracktion::AudioFileCache::Reader::Ptr> readers;
    const auto openStart = std::chrono::steady_clock::now();
    for (const auto& file : closed)
    {
        readers.push_back (files.cache.createReader (file));
        float level = 0.0f;
        CHECK (readers.back()->getRange (1, level, level, level, level, -1));
    }
    const auto opening = millisecondsSince (openStart);
    std::cout << "T-193 AC2: transport.play with 100 clips took " << total << " ms, opening 100 files " << opening
              << " ms\n";
    CHECK (opening < 500.0); // about 10 ms; generous for a busy machine
}

TEST_CASE ("T-193 a clip whose file is missing does not delay the start or the other clips",
           "[playback-start][realtime]")
{
    const std::string format = GENERATE ("wav", "flac");
    CAPTURE (format);
    Rig rig;
    rig.import (rig.audioTrack(), rig.write (noise (2, 1.0, 1), "wav"), 0.0);
    const auto expected = rig.render (0, 9600);
    const auto missing = rig.import (rig.audioTrack(), rig.write (noise (2, 1.0, 2), format), 0.0);
    for (auto* clip : rig.audioClips())
        if (clip->itemID.toString().toStdString() == missing)
            REQUIRE (clip->getPlaybackFile().getFile().deleteFile());
    const auto played = rig.captureStart (9600,
                                          [&]
                                          {
                                              const auto start = std::chrono::steady_clock::now();
                                              rig.run ("transport.play");
                                              CHECK (millisecondsSince (start) < 1000.0);
                                          });
    checkSame (played, expected);
}

TEST_CASE ("T-193 a FLAC clip that starts late in its file is decompressed before playback, within a time limit",
           "[playback-start][realtime]")
{
    Rig rig;
    // Beats 40 to 42 of the file are samples 960000 to 1008000, far behind the part that is there at once.
    const auto clip = rig.import (rig.audioTrack(), rig.write (noise (1, 30.0, 1), "flac"), 0.0);
    rig.run ("clip.resize", {{"clipId", clip}, {"length", 2.0}});
    rig.run ("clip.setOffset", {{"clipId", clip}, {"offset", 40.0}});
    auto& edit = rig.edit();
    edit.getTransport().ensureContextAllocated();
    const auto position = [] (double seconds) { return tracktion::TimePosition::fromSeconds (seconds); };

    // Nothing sounds there, so there is nothing to wait for.
    CHECK (vibe::model::waitForCompressedAudio (edit, position (3.0), std::chrono::milliseconds (0)));
    // The limit holds.
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE (vibe::model::waitForCompressedAudio (edit, position (0.0), std::chrono::milliseconds (0)));
    CHECK (millisecondsSince (start) < 100.0);

    REQUIRE (vibe::model::waitForCompressedAudio (edit, position (0.0), std::chrono::seconds (60)));
    const auto played = rig.captureStart (9600, [&] { rig.run ("transport.play"); });
    checkSame (played, rig.render (0, 9600));
}

TEST_CASE ("T-193 AC3 no audio block sounds twice in 400 starts", "[playback-start][realtime]")
{
    // The shortest blocks: without the fix an audio block falls between Tracktion's two steps in many of the starts.
    constexpr int blockSize = 32;
    const auto looped = GENERATE (false, true);
    CAPTURE (looped);
    Rig rig (blockSize);
    const auto track = rig.audioTrack();
    if (looped)
    {
        // Tracktion's first step starts at the loop start, before the second one goes to beat 1.
        rig.import (track, rig.write (noise (1, 0.1, 4), "wav"), 0.0);
        rig.run ("transport.setLoop", {{"enabled", true}, {"start", 0.0}, {"length", 8.0}});
    }
    rig.import (track, rig.write (noise (1, 1.0, 3), "wav"), 1.0);
    const auto expected = rig.render (samplesPerBeat, 10 * blockSize);

    int wrong = 0;
    for (int i = 0; i < 400; ++i)
    {
        rig.run ("transport.setPosition", {{"position", 1.0}});
        const auto played = rig.captureStart (expected.getNumSamples(), [&] { rig.run ("transport.play"); });
        // An extra block moves everything after it. The first block is not compared: after a jump, Tracktion's
        // resampler plays it 2 samples early (also without T-193).
        bool same = true;
        for (int s = 2 * blockSize; s < played.getNumSamples(); ++s)
            same = same && std::abs (played.getSample (0, s) - expected.getSample (0, s)) < 1.0e-4f;
        wrong += same ? 0 : 1;
    }
    CHECK (wrong == 0);
}

namespace
{
/** Tries, from another thread, to get between two audio blocks whenever the transport position changes. */
struct BlockIntruder final : juce::ValueTree::Listener
{
    BlockIntruder (tracktion::Edit& edit)
        : transport (edit.getTransport().state)
        , lock (edit.engine.getDeviceManager().deviceManager.getAudioCallbackLock())
    {
        transport.addListener (this);
    }
    ~BlockIntruder() override { transport.removeListener (this); }

    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier& property) override
    {
        if (property != tracktion::IDs::position)
            return;
        ++changes;
        std::thread (
            [this]
            {
                // The audio thread holds the lock for a part of every block only.
                const auto start = std::chrono::steady_clock::now();
                while (millisecondsSince (start) < 100.0)
                {
                    if (const juce::ScopedTryLock attempt (lock); attempt.isLocked())
                    {
                        ++intrusions;
                        return;
                    }
                    std::this_thread::sleep_for (std::chrono::microseconds (100));
                }
            })
            .join();
    }

    juce::ValueTree transport;
    const juce::CriticalSection& lock;
    int changes = 0;
    int intrusions = 0;
};
} // namespace

TEST_CASE ("T-193 AC3 no audio block can run while Tracktion starts the play head", "[playback-start][realtime]")
{
    Rig rig;
    rig.audioTrack();
    rig.run ("transport.setLoop", {{"enabled", true}, {"start", 4.0}, {"length", 4.0}});
    rig.run ("transport.play");
    rig.run ("transport.pause");
    rig.run ("transport.setPosition", {{"position", 1.0}});
    pumpMessageLoop (300); // Tracktion's timers have stored their position
    {
        // From outside the loop, Tracktion moves the position to the loop start on its way to starting the play head.
        BlockIntruder intruder (rig.edit());
        rig.run ("transport.play");
        CHECK (intruder.changes > 0);
        CHECK (intruder.intrusions == 0);
    }
    rig.run ("transport.stop");
}
