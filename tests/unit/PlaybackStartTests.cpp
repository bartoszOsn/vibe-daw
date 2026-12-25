// T-193: the start of playback. A clip whose audio file Tracktion has not read before sounds from its first sample, and
// no audio block is played twice.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/CompressedAudio.h"
#include "vibe/model/Project.h"
#include "vibe/model/Transport.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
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
    explicit Rig (int bufferSize = 256, vibe::AudioDeviceMode mode = vibe::AudioDeviceMode::nullRealtime)
        : host (options (settings, bufferSize, mode))
        , dispatcher (host.engine())
    {
        REQUIRE (host.audioDeviceError().empty());
        // As in the running engine, Tracktion knows its output before the first command: without it, a graph is empty.
        // Its first scan for MIDI devices (5 ms after the engine start) restarts playback, so it must be over too.
        host.engine().getDeviceManager().dispatchPendingUpdates();
        pumpMessageLoop (100);
        if (mode == vibe::AudioDeviceMode::test)
            settleInputs();
        run ("project.new");
    }

    /** Waits for the test MIDI input, whose arrival rebuilds the device lists (RecordingTests.cpp, settleDevices()). */
    void settleInputs()
    {
        auto& devices = host.engine().getDeviceManager();
        auto& storage = host.engine().getPropertyStorage();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (15);
        const auto settled = [&]
        {
            return devices.findMidiInputDeviceForID (vibe::audio::testMidiInputDeviceId()) != nullptr &&
                   devices.getDefaultMidiInDeviceID() ==
                       storage.getProperty (tracktion::SettingID::defaultMidiInDevice).toString() &&
                   devices.getDefaultMidiOutDeviceID() ==
                       storage.getProperty (tracktion::SettingID::defaultMidiOutDevice).toString();
        };
        while (!settled() && std::chrono::steady_clock::now() < deadline)
            pumpMessageLoop (5);
        REQUIRE (settled());
        devices.dispatchPendingUpdates();
    }

    static vibe::EngineHostOptions options (const vibe::test::TempDir& settingsDir, int bufferSize,
                                            vibe::AudioDeviceMode mode)
    {
        vibe::EngineHostOptions result;
        result.applicationName = "VibeDAWTests";
        result.settingsDirectory = settingsDir.path();
        result.audioDevice = mode;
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

    /** A track that records the first test input, which never reaches the output. */
    void armedTrack()
    {
        const auto track = audioTrack();
        run ("track.setInput", {{"trackId", track}, {"audioChannels", json::array ({"Test In 1"})}});
        run ("track.setMonitor", {{"trackId", track}, {"monitor", "off"}});
        run ("track.setArmed", {{"trackId", track}, {"armed", true}});
    }

    /** transport.record, until the take has begun: the command leaves the start to the message loop. */
    void startRecording()
    {
        run ("transport.record");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (15);
        while (!edit().getTransport().isRecording() && std::chrono::steady_clock::now() < deadline)
            pumpMessageLoop (1);
        REQUIRE (edit().getTransport().isRecording());
    }

    /** A clip at beat 0 that plays its FLAC file from beat 16 (sample 384000) on, far behind the part that is
        decompressed at once. `file`: 10 s. */
    std::string importDeepFlac (const std::string& track, const juce::AudioBuffer<float>& audio)
    {
        const auto clip = import (track, write (audio, "flac"), 0.0);
        run ("clip.resize", {{"clipId", clip}, {"length", 4.0}});
        run ("clip.setOffset", {{"clipId", clip}, {"offset", 16.0}});
        return clip;
    }

    /** The nodes of the playback graph that listen to a track: a new graph has new ones. */
    std::vector<tracktion::AudioTrack::Listener*> graphNodes()
    {
        std::vector<tracktion::AudioTrack::Listener*> nodes;
        for (auto* track : tracktion::getAudioTracks (edit()))
            for (auto* listener : track->getListeners().getListeners())
                nodes.push_back (listener);
        return nodes;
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

/** `firstCompared`: samples before it only count for samplesLost(). */
void checkSame (const juce::AudioBuffer<float>& actual, const juce::AudioBuffer<float>& expected, int firstCompared = 0)
{
    CHECK (samplesLost (actual, expected) == 0);
    REQUIRE (actual.getNumSamples() == expected.getNumSamples());
    int different = 0;
    int firstDifferent = -1;
    int lastDifferent = -1;
    for (int i = firstCompared; i < actual.getNumSamples(); ++i)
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

namespace
{
/** Counts on which thread WAV files are opened for playback. */
class CountingWavFormat final : public juce::WavAudioFormat
{
public:
    /** Also notes which thread is the audio thread. */
    struct Counts final : vibe::audio::OutputTap
    {
        void outputBlock (std::int64_t, const float* const*, int, int) noexcept override
        {
            audioThread.store (juce::Thread::getCurrentThreadId());
        }
        std::atomic<juce::Thread::ThreadID> audioThread{};
        std::atomic<int> onMessageThread{0};
        std::atomic<int> onAudioThread{0};
    };

    explicit CountingWavFormat (Counts& countsToUse)
        : counts (countsToUse)
    {
    }

    using juce::WavAudioFormat::createMemoryMappedReader;
    juce::MemoryMappedAudioFormatReader* createMemoryMappedReader (const juce::File& file) override
    {
        if (juce::MessageManager::existsAndIsCurrentThread())
            ++counts.onMessageThread;
        else if (juce::Thread::getCurrentThreadId() == counts.audioThread.load())
            ++counts.onAudioThread;
        return juce::WavAudioFormat::createMemoryMappedReader (file);
    }

private:
    Counts& counts;
};
} // namespace

TEST_CASE ("T-193 AC2 the graph of 100 clips opens their files on the message thread before playback starts",
           "[playback-start][realtime]")
{
    CountingWavFormat::Counts opened;
    Rig rig;
    auto& formats = rig.host.engine().getAudioFileFormatManager().readFormatManager;
    formats.clearFormats();
    formats.registerFormat (std::make_unique<CountingWavFormat> (opened).release(), true); // the manager owns it
    rig.device().setOutputTap (&opened);

    for (int i = 0; i < 100; ++i)
        rig.import (rig.audioTrack(), rig.write (noise (2, 0.2, i), "wav"), 0.0);
    REQUIRE (opened.audioThread.load() != juce::Thread::ThreadID{});
    opened.onMessageThread = 0;
    const auto start = std::chrono::steady_clock::now();
    rig.run ("transport.play");
    const auto total = millisecondsSince (start);
    CHECK (rig.closedFiles() == 0);
    // Tracktion's own thread also polls and may open some of the files first; without the fix it opens all of them.
    CHECK (opened.onMessageThread.load() > 0);
    pumpMessageLoop (100);
    CHECK (opened.onAudioThread.load() == 0);
    CHECK (total < 1000.0); // about 30 ms; generous for a busy machine
    rig.device().setOutputTap (nullptr);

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

TEST_CASE ("T-193 AC1 the first playback of a warped clip equals the offline render and never waits for its own file",
           "[playback-start][realtime][clip-warp]")
{
    const std::string format = GENERATE ("wav", "flac");
    const bool deep = GENERATE (false, true);
    CAPTURE (format, deep);
    Rig rig;
    const auto clip = rig.import (rig.audioTrack(), rig.write (noise (1, 16.0, 1), format), 0.0);
    rig.run ("clip.setWarp", {{"clipId", clip}, {"enabled", true}, {"sourceBpm", 100.0}}); // project: 120 BPM
    rig.run ("clip.resize", {{"clipId", clip}, {"length", 2.0}});
    if (deep) // beat 20 of the file is sample 576000, far behind the part that is decompressed at once
        rig.run ("clip.setOffset", {{"clipId", clip}, {"offset", 20.0}});
    auto& warped = *rig.dispatcher.context().project()->warpedAudio();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (120);
    // Not isStretching(): the clip learns of its finished copy a moment later, with the next message.
    while (warped.lacksCopies() && std::chrono::steady_clock::now() < deadline)
        pumpMessageLoop (5);
    REQUIRE_FALSE (warped.lacksCopies());

    // Nothing has played the file itself, so no part of it that lies this deep is decompressed.
    CHECK (vibe::model::waitForCompressedAudio (rig.edit(), tracktion::TimePosition(), std::chrono::milliseconds (0)));
    const auto played = rig.captureStart (9600, [&] { rig.run ("transport.play"); });
    CHECK (rig.dispatcher.context().project()->playback().wasCompressedAudioReady());
    checkSame (played, rig.render (0, 9600));
}

TEST_CASE ("T-193 a warped FLAC clip whose stretching is unfinished is waited for and plays its own file in time",
           "[playback-start][realtime][clip-warp]")
{
    const bool looped = GENERATE (false, true);
    CAPTURE (looped);
    Rig rig;
    // Each sample tells its place within its second of the file. 4 minutes: stretching outlasts this test.
    constexpr int period = 48000;
    const auto valueAt = [] (int fileSample)
    { return 0.1f + 0.8f * static_cast<float> (fileSample % period) / period; };
    juce::AudioBuffer<float> audio (1, 240 * period);
    for (int i = 0; i < audio.getNumSamples(); ++i)
        audio.setSample (0, i, valueAt (i));
    const auto clip = rig.import (rig.audioTrack(), rig.write (audio, "flac"), 0.0);
    // Half the project tempo: the file plays at double speed. Beat 200 of the song's grid is second 200 of the file.
    rig.run ("clip.setWarp", {{"clipId", clip}, {"enabled", true}, {"sourceBpm", 60.0}});
    rig.run ("clip.resize", {{"clipId", clip}, {"length", 2.0}});
    if (looped)
        rig.run ("clip.setLoop", {{"clipId", clip}, {"enabled", true}, {"loopStart", 200.0}, {"loopLength", 1.0}});
    else
        rig.run ("clip.setOffset", {{"clipId", clip}, {"offset", 200.0}});
    constexpr int firstFileSample = 200 * period;
    auto& edit = rig.edit();
    edit.getTransport().ensureContextAllocated();

    CHECK_FALSE (vibe::model::waitForCompressedAudio (edit, tracktion::TimePosition(), std::chrono::milliseconds (0)));
    REQUIRE (vibe::model::waitForCompressedAudio (edit, tracktion::TimePosition(), std::chrono::seconds (60)));
    // The wait was for the part that plays, at the speed at which it plays.
    const auto reader = edit.engine.getBufferedAudioFileManager().get (rig.audioClips().front()->getOriginalFile());
    REQUIRE (reader != nullptr);
    float value = 0.0f;
    const std::array<int*, 1> destination{reinterpret_cast<int*> (&value)};
    CHECK (reader->readSamples (destination.data(), 1, 0, firstFileSample + period - 1, 1));

    const auto played = rig.captureStart (9600, [&] { rig.run ("transport.play"); });
    REQUIRE (rig.dispatcher.context().project()->warpedAudio()->isStretching());
    float worst = 0.0f;
    for (int i = 0; i < played.getNumSamples(); ++i)
        worst = std::max (worst, std::abs (played.getSample (0, i) - valueAt (firstFileSample + 2 * i)));
    CHECK (worst < 0.001f); // 60 samples of the file, 0.6 ms
}

namespace
{
/** Runs `start` and returns true if FLAC data may be missing although the engine waited for it: a start waits at most
    100 ms (ADR T-193-2), which a busy machine can need. A start that did not take that long has no such excuse. Asks
   for the result of the wait itself: the data may be complete by now. */
bool waitedInVain (Rig& rig, const std::function<void()>& start)
{
    const auto begin = std::chrono::steady_clock::now();
    start();
    const auto took = millisecondsSince (begin);
    return took >= static_cast<double> (vibe::model::maxCompressedAudioWait.count()) &&
           !rig.dispatcher.context().project()->playback().wasCompressedAudioReady();
}
} // namespace

TEST_CASE ("T-193 AC1 transport.play and transport.record wait for a FLAC clip that starts late in its file",
           "[playback-start][realtime][recording][testdevices]")
{
    const std::string command = GENERATE ("transport.play", "transport.record");
    CAPTURE (command);
    Rig rig (256, vibe::AudioDeviceMode::test);
    int compared = 0;
    for (int i = 0; i < 4; ++i)
    {
        CAPTURE (i);
        rig.run ("project.new");
        if (command == "transport.record")
            rig.armedTrack();
        const auto track = rig.audioTrack();
        const auto audio = noise (2, 10.0, i);
        const auto start = [&] { command == "transport.record" ? rig.startRecording() : void (rig.run (command)); };
        bool late = false;
        const auto played = rig.captureStart (9600,
                                              [&]
                                              {
                                                  // Directly before the start: an armed track has a playback graph
                                                  // while stopped, which would decompress the file in the meantime.
                                                  rig.importDeepFlac (track, audio);
                                                  late = waitedInVain (rig, start);
                                              });
        if (late)
            continue;
        ++compared;
        checkSame (played, rig.render (0, 9600));
    }
    CHECK (compared > 0);
}

TEST_CASE ("T-193 AC1 a version switch while playing waits for a FLAC clip that starts late in its file",
           "[playback-start][realtime]")
{
    Rig rig;
    int compared = 0;
    for (int i = 0; i < 4; ++i)
    {
        CAPTURE (i);
        // Version "with clips": a WAV clip on the left and a FLAC clip on the right, together from beat 0 on. The
        // project goes on without them, so nothing has read the files before the switch.
        rig.run ("project.new");
        auto left = noise (2, 2.0, 10 + i);
        left.clear (1, 0, left.getNumSamples());
        auto right = noise (2, 10.0, 20 + i);
        right.clear (0, 0, right.getNumSamples());
        const auto wavClip = rig.import (rig.audioTrack(), rig.write (left, "wav"), 0.0);
        const auto flacClip = rig.importDeepFlac (rig.audioTrack(), right);
        const auto path = rig.files.file ("Switch" + juce::String (i) + ".vibe").getFullPathName().toStdString();
        rig.run ("project.save", {{"path", path}});
        const auto id = rig.run ("version.save", {{"name", "with clips"}}).at ("version").at ("id");
        rig.run ("clip.delete", {{"clipId", wavClip}});
        rig.run ("clip.delete", {{"clipId", flacClip}});
        rig.run ("transport.play");

        bool late = false;
        const auto played = rig.captureStart (
            2400, [&] { late = waitedInVain (rig, [&] { rig.run ("version.switch", {{"id", id}}); }); });
        if (late)
            continue;
        ++compared;
        int missing = 0;
        while (missing < played.getNumSamples() && std::abs (played.getSample (1, missing)) <= 0.0f)
            ++missing;
        CHECK (missing == 0); // the right side starts with the left one
    }
    CHECK (compared > 0);
}

TEST_CASE ("T-193 AC1 a recording with count-in plays the clips under the count-in from their first sample",
           "[playback-start][realtime][recording][testdevices]")
{
    Rig rig (256, vibe::AudioDeviceMode::test);
    rig.armedTrack();
    rig.import (rig.audioTrack(), rig.write (noise (2, 3.0, 1), "wav"), 0.0);
    rig.run ("transport.setMetronome", {{"countInBars", 1}});
    rig.run ("transport.setPosition", {{"position", 5.0}});
    // The playhead starts 4.5 beats before the take: at beat 0.5, half a beat before the first click.
    // Tracktion works out that position as a time, which can round to the next sample.
    const auto played = rig.captureStart (9600, [&] { rig.startRecording(); });
    const auto rounded = samplesLost (played, rig.render (samplesPerBeat / 2, 9600));
    CHECK (rounded >= 0);
    CHECK (rounded <= 1);
    // After the jump to that position, Tracktion's resampler plays the first block up to 2 samples early (also without
    // T-193), so only the presence of the first block is checked.
    checkSame (played, rig.render (samplesPerBeat / 2 + rounded, 9600), 256);
}

TEST_CASE ("T-193 AC1 the play button of a MIDI keyboard starts a clip with its first sample",
           "[playback-start][realtime][midi][testdevices]")
{
    Rig rig (256, vibe::AudioDeviceMode::test);
    vibe::rpc::RpcServer server (rig.dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());
    vibe::audio::TestMidiEvent play; // MIDI Machine Control "play"
    play.bytes = {0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7};
    play.size = 6;
    for (int i = 0; i < 4; ++i)
    {
        CAPTURE (i);
        rig.run ("project.new");
        rig.import (rig.audioTrack(), rig.write (noise (2, 1.0, i), "wav"), 0.0);
        const auto played =
            rig.captureStart (9600,
                              [&]
                              {
                                  const std::vector<vibe::audio::TestMidiEvent> events{play};
                                  REQUIRE (rig.host.testDevices()->midiInput().inject (events, true).error.empty());
                              });
        checkSame (played, rig.render (0, 9600));
    }
}

TEST_CASE ("T-193 no graph is built after the start of playback", "[playback-start][realtime][recording][testdevices]")
{
    const std::string command = GENERATE ("transport.play", "transport.record", "version.switch");
    const bool again = GENERATE (false, true); // the playback context is there, with a change it has not seen
    CAPTURE (command, again);
    Rig rig (256, vibe::AudioDeviceMode::test);
    json params = json::object();
    const auto track = rig.audioTrack();
    rig.import (track, rig.write (noise (1, 1.0, 1), "wav"), 0.0);
    if (command == "transport.record")
        rig.armedTrack();
    if (command == "version.switch")
    {
        rig.run ("project.save", {{"path", rig.files.file ("Project.vibe").getFullPathName().toStdString()}});
        params["id"] = rig.run ("version.save", {{"name", "first"}}).at ("version").at ("id");
        rig.run ("transport.play");
    }
    else if (again)
    {
        rig.run ("transport.play");
        rig.run ("transport.stop");
        pumpMessageLoop (50);
    }
    if (again)
        rig.import (track, rig.write (noise (1, 1.0, 2), "wav"), 4.0);

    std::vector<tracktion::AudioTrack::Listener*> nodes;
    if (command == "transport.record")
    {
        // The nodes that the take starts with; the command itself leaves the start to the message loop.
        auto& playback = rig.dispatcher.context().project()->playback();
        playback.setRecordStartHookForTesting ([&] (tracktion::InputDeviceInstance&) { nodes = rig.graphNodes(); });
        rig.startRecording();
        playback.setRecordStartHookForTesting ({});
    }
    else
    {
        rig.run (command, params);
        nodes = rig.graphNodes();
    }
    CHECK_FALSE (nodes.empty());
    pumpMessageLoop (100);
    CHECK (rig.graphNodes() == nodes);
    rig.run ("transport.stop");
}

namespace
{
/** Counts the playback graphs it becomes a part of. */
class GraphCounter final : public tracktion::Plugin
{
public:
    explicit GraphCounter (tracktion::PluginCreationInfo info)
        : Plugin (info)
    {
    }
    ~GraphCounter() override { notifyListenersOfDeletion(); }

    static const char* getPluginName() { return "GraphCounter"; }
    static inline const char* xmlTypeName = "graphCounter";

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getSelectableDescription() override { return getPluginName(); }
    void initialise (const tracktion::PluginInitialisationInfo&) override { ++graphs; }
    void initialiseWithoutStopping (const tracktion::PluginInitialisationInfo&) override { ++graphs; }
    void deinitialise() override {}
    void applyToBuffer (const tracktion::PluginRenderContext&) override {}

    int graphs = 0;
};
} // namespace

TEST_CASE ("T-193 AC2 the first start of playback builds one graph", "[playback-start][realtime]")
{
    Rig rig;
    auto& plugins = rig.host.engine().getPluginManager();
    plugins.createBuiltInType<GraphCounter>();
    rig.import (rig.audioTrack(), rig.write (noise (1, 1.0, 1), "wav"), 0.0);
    const auto plugin = rig.edit().getPluginCache().createNewPlugin (GraphCounter::xmlTypeName, {});
    auto* counter = dynamic_cast<GraphCounter*> (plugin.get());
    REQUIRE (counter != nullptr);
    tracktion::getAudioTracks (rig.edit()).getFirst()->pluginList.insertPlugin (plugin, 0, nullptr);
    // Not by command: the plugin was not added by one, which the next command would refuse.
    auto& playback = rig.dispatcher.context().project()->playback();
    playback.play();
    pumpMessageLoop (100);
    CHECK (counter->graphs == 1);
    playback.stop();
}

TEST_CASE ("T-193 the metronome's first click is complete in every first playback",
           "[playback-start][realtime][metronome]")
{
    Rig rig;
    juce::AudioBuffer<float> expected;
    int different = 0;
    for (int i = 0; i < 40; ++i)
    {
        rig.run ("project.new");
        // Several tracks: a start that meets a second graph loses a block more often.
        for (int t = 0; t < 4; ++t)
            rig.import (rig.audioTrack(), rig.write (noise (1, 0.1, t), "wav"), 16.0);
        rig.run ("transport.setMetronome", {{"enabled", true}});
        const auto played = rig.captureStart (2400, [&] { rig.run ("transport.play"); });
        if (i == 0)
            expected = played;
        bool same = true;
        for (int s = 0; s < played.getNumSamples(); ++s)
            same = same && std::abs (played.getSample (0, s) - expected.getSample (0, s)) < 1.0e-4f;
        different += same ? 0 : 1;
    }
    CHECK (different == 0);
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

namespace
{
/** Counts the notes the device plays: sound after at least 20 ms of silence. Audio thread: no allocation or locks. */
class NoteCounter final : public vibe::audio::OutputTap
{
public:
    void outputBlock (std::int64_t, const float* const* channels, int, int numSamples) noexcept override
    {
        for (int i = 0; i < numSamples; ++i)
        {
            if (std::abs (channels[0][i]) < 1.0e-4f)
            {
                ++silent;
                continue;
            }
            if (silent >= 960)
                notes.fetch_add (1);
            silent = 0;
        }
        samples.fetch_add (numSamples);
    }

    std::atomic<int> notes{0};
    std::atomic<std::int64_t> samples{0};

private:
    int silent = 960;
};

/** A MIDI track with a built-in instrument whose sounds are over after 50 to 150 ms. */
std::string instrumentTrack (Rig& rig, const std::string& instrument)
{
    const auto track = rig.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    const auto device = rig.run ("device.addInstrument", {{"trackId", track}, {"pluginId", instrument}})
                            .at ("device")
                            .at ("id")
                            .get<std::string>();
    if (instrument == "sampler")
    {
        const auto file = rig.write (noise (1, 0.05, 1), "wav").getFullPathName().toStdString();
        rig.run ("sampler.setSounds", {{"deviceId", device}, {"sounds", json::array ({{{"filePath", file}}})}});
    }
    const auto set = [&] (const char* parameter, double value)
    { rig.run ("device.setParameter", {{"deviceId", device}, {"parameterId", parameter}, {"value", value}}); };
    if (instrument == "synth")
        set ("ampEnvRelease", 5.0);
    if (instrument == "drumSynth")
        set ("closedHatDecay", 20.0);
    return track;
}

/** A clip with a short note (a closed hi-hat for the drum synth) at its start. */
void noteAt (Rig& rig, const std::string& track, double beat)
{
    const auto clip =
        rig.run ("clip.createMidi", {{"trackId", track}, {"start", beat}, {"length", 1.0}}).at ("clip").at ("id");
    rig.run ("notes.add",
             {{"clipId", clip},
              {"notes", json::array ({{{"pitch", 42}, {"start", 0.0}, {"length", 0.1}, {"velocity", 127}}})}});
}

/** Whether a note is heard within 0.2 s of device time after `action`. */
bool noteHeardAfter (NoteCounter& counter, const std::function<void()>& action)
{
    const auto wait = [&] (const std::function<bool()>& done)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (20);
        while (!done() && std::chrono::steady_clock::now() < deadline)
            pumpMessageLoop (1);
        REQUIRE (done());
    };
    const auto quietFrom = counter.samples.load() + 9600; // the note before is over
    wait ([&] { return counter.samples.load() >= quietFrom; });
    const auto before = counter.notes.load();
    action();
    const auto end = counter.samples.load() + 9600;
    wait ([&] { return counter.notes.load() > before || counter.samples.load() >= end; });
    return counter.notes.load() > before;
}
} // namespace

TEST_CASE ("T-193 a MIDI note at the start position is heard on every way into playback", "[playback-start][realtime]")
{
    const std::string instrument = GENERATE ("synth", "sampler", "drumSynth");
    CAPTURE (instrument);
    Rig rig;
    NoteCounter counter;
    rig.device().setOutputTap (&counter);
    int first = 0, later = 0, moved = 0, afterEdit = 0;
    constexpr int rounds = 10;
    for (int i = 0; i < rounds; ++i)
    {
        rig.run ("project.new");
        const auto track = instrumentTrack (rig, instrument);
        noteAt (rig, track, 0.0);
        noteAt (rig, track, 64.0);
        const auto play = [&] { rig.run ("transport.play"); };
        first += noteHeardAfter (counter, play);
        moved += noteHeardAfter (counter, [&] { rig.run ("transport.setPosition", {{"position", 64.0}}); });
        rig.run ("transport.stop");
        rig.run ("transport.setPosition", {{"position", 0.0}});
        later += noteHeardAfter (counter, play);
        rig.run ("transport.stop");
        rig.run ("transport.setPosition", {{"position", 0.0}});
        // The graph is built again directly before the start.
        rig.run ("track.setMute", {{"trackId", track}, {"muted", true}});
        rig.run ("track.setMute", {{"trackId", track}, {"muted", false}});
        noteAt (rig, track, 32.0);
        afterEdit += noteHeardAfter (counter, play);
        rig.run ("transport.stop");
    }
    rig.device().setOutputTap (nullptr);
    CHECK (first == rounds);
    CHECK (moved == rounds);
    CHECK (later == rounds);
    CHECK (afterEdit == rounds);
}

TEST_CASE ("T-193 a MIDI note at the loop start is heard in every pass while the graph is built again and again",
           "[playback-start][realtime]")
{
    const std::string instrument = GENERATE ("synth", "sampler", "drumSynth");
    CAPTURE (instrument);
    Rig rig (32); // many blocks: without the patch of the node player, a rebuild costs one now and then
    noteAt (rig, instrumentTrack (rig, instrument), 0.0);
    constexpr int passes = 40;
    constexpr int passLength = samplesPerBeat / 2;
    rig.run ("transport.setLoop", {{"enabled", true}, {"start", 0.0}, {"length", 0.5}});
    NoteCounter counter;
    rig.device().setOutputTap (&counter);
    rig.run ("transport.play");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (60);
    while (counter.notes.load() == 0 && std::chrono::steady_clock::now() < deadline)
        pumpMessageLoop (1);
    REQUIRE (counter.notes.load() == 1);
    // The first note began at most a few blocks ago. Half a pass later, count whole passes.
    const auto begin = counter.samples.load() + passLength / 2;
    while (counter.samples.load() < begin)
        pumpMessageLoop (1);
    const auto before = counter.notes.load();
    int graphs = 0;
    while (counter.samples.load() < begin + std::int64_t{passes} * passLength &&
           std::chrono::steady_clock::now() < deadline)
    {
        rig.edit().restartPlayback();
        rig.edit().dispatchPendingUpdatesSynchronously();
        ++graphs;
    }
    const auto heard = counter.notes.load() - before;
    rig.device().setOutputTap (nullptr);
    rig.run ("transport.stop");
    CAPTURE (graphs);
    CHECK (graphs > passes);
    CHECK (heard == passes);
}

namespace
{
/** Plays 1 on one channel. */
class ConstantNode final : public tracktion::graph::Node
{
public:
    tracktion::graph::NodeProperties getNodeProperties() override { return {true, false, 1, 0, 1}; }
    bool isReadyToProcess() override { return true; }
    void process (ProcessContext& context) override
    {
        context.buffers.audio.clear();
        for (choc::buffer::FrameCount i = 0; i < context.buffers.audio.getNumFrames(); ++i)
            context.buffers.audio.getSample (0, i) = 1.0f;
    }
};

/** Calls `whileLocked` whenever the player has its threads created, which it does with its process lock held. */
struct ObservedThreadPool final : tracktion::graph::LockFreeMultiThreadedNodePlayer::ThreadPool
{
    ObservedThreadPool (tracktion::graph::LockFreeMultiThreadedNodePlayer& p, std::function<void()>& callback)
        : ThreadPool (p)
        , whileLocked (callback)
    {
    }
    void createThreads (size_t, juce::AudioWorkgroup) override
    {
        if (whileLocked)
            whileLocked();
    }
    void clearThreads() override {}
    void signalOne() override {}
    void signal (int) override {}
    void signalAll() override {}
    void waitForFinalNode() override {}

    std::function<void()>& whileLocked;
};
} // namespace

TEST_CASE ("T-193 the node player loses no audio block while a new graph replaces the one that plays",
           "[playback-start]")
{
    using Player = tracktion::graph::LockFreeMultiThreadedNodePlayer;
    std::function<void()> whileLocked;
    Player player ([&] (Player& p) { return std::make_unique<ObservedThreadPool> (p, whileLocked); });
    player.setNumThreads (0);
    player.setNode (std::make_unique<ConstantNode>(), sampleRate, 64);

    std::int64_t position = 0;
    int lost = 0;
    const auto playBlock = [&]
    {
        juce::AudioBuffer<float> audio (1, 64);
        audio.clear();
        tracktion::MidiMessageArray midi;
        player.process ({64, {position, position + 64}, {tracktion::graph::toBufferView (audio), midi}});
        position += 64;
        lost += audio.getSample (0, 0) < 0.5f ? 1 : 0;
    };
    playBlock();
    REQUIRE (lost == 0);
    whileLocked = playBlock; // an audio block that comes while the lock is held, if it is
    player.setNode (std::make_unique<ConstantNode>(), sampleRate, 64);
    whileLocked = {};
    playBlock();
    CHECK (lost == 0);
}

namespace
{
/** Holds the audio thread inside a block, before the plugins behind it on its track, once when told to. */
class HoldingPlugin final : public tracktion::Plugin
{
public:
    explicit HoldingPlugin (tracktion::PluginCreationInfo info)
        : Plugin (info)
    {
    }
    ~HoldingPlugin() override { notifyListenersOfDeletion(); }

    static const char* getPluginName() { return "Holding"; }
    static inline const char* xmlTypeName = "holding";

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getSelectableDescription() override { return getPluginName(); }
    void initialise (const tracktion::PluginInitialisationInfo&) override {}
    void deinitialise() override {}
    bool takesMidiInput() override { return true; }
    void applyToBuffer (const tracktion::PluginRenderContext&) override
    {
        if (!hold.exchange (false))
            return;
        holding = true;
        std::this_thread::sleep_for (std::chrono::milliseconds (100));
    }

    std::atomic<bool> hold{false};
    std::atomic<bool> holding{false};
};
} // namespace

TEST_CASE ("T-193 a drum rings on when playback starts in the middle of an audio block", "[playback-start][realtime]")
{
    // The drum synth fades its drums at an all-notes-off, but not at the one that comes with a start. If the play head
    // starts while a block is played, the synth sees the start in that block and the all-notes-off in the next one.
    Rig rig;
    rig.host.engine().getPluginManager().createBuiltInType<HoldingPlugin>();
    const auto track = rig.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
    const auto drums =
        rig.run ("device.addInstrument", {{"trackId", track}, {"pluginId", "drumSynth"}}).at ("device").at ("id");
    rig.run ("device.setParameter", {{"deviceId", drums}, {"parameterId", "cymbalDecay"}, {"value", 6000}});
    const auto clip =
        rig.run ("clip.createMidi", {{"trackId", track}, {"start", 0.0}, {"length", 1.0}}).at ("clip").at ("id");
    rig.run ("notes.add",
             {{"clipId", clip},
              {"notes", json::array ({{{"pitch", 49}, {"start", 0.0}, {"length", 0.1}, {"velocity", 127}}})}});
    const auto plugin = rig.edit().getPluginCache().createNewPlugin (HoldingPlugin::xmlTypeName, {});
    auto* holder = dynamic_cast<HoldingPlugin*> (plugin.get());
    REQUIRE (holder != nullptr);
    tracktion::getAudioTracks (rig.edit()).getFirst()->pluginList.insertPlugin (plugin, 0, nullptr);

    // Not by command: the plugin was not added by one, which the next command would refuse.
    auto& playback = rig.dispatcher.context().project()->playback();
    playback.play();
    pumpMessageLoop (400);
    playback.stop();
    // The start is then exactly where the play head stands: only the play state tells the synth that it is a start.
    rig.edit().getTransport().setPosition (tracktion::TimePosition::fromSeconds (1.0));
    pumpMessageLoop (50);

    holder->hold = true;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (20);
    while (!holder->holding && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    REQUIRE (holder->holding);
    playback.play();
    pumpMessageLoop (300); // the rest of the held block, and a fade

    NoteCounter counter;
    rig.device().setOutputTap (&counter);
    pumpMessageLoop (50);
    rig.device().setOutputTap (nullptr);
    playback.stop();
    CHECK (counter.notes.load() > 0);
}

// T-198: a change of the loop reaches the play head at once and between two audio blocks.
namespace
{
double positionOf (const json& state)
{
    return state.at ("position").get<double>();
}

const tracktion::graph::PlayHead& playHeadOf (Rig& rig)
{
    auto* context = rig.edit().getTransport().getCurrentPlaybackContext();
    REQUIRE (context != nullptr);
    REQUIRE (context->getNodePlayHead() != nullptr);
    return *context->getNodePlayHead();
}

/** Waits for a few audio blocks without the message loop, so Tracktion's transport timer cannot run in between. */
void waitForBlocks (Rig& rig, int count = 4)
{
    const auto target = rig.device().getCallbackCount() + static_cast<std::uint64_t> (count);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while (rig.device().getCallbackCount() < target && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    REQUIRE (rig.device().getCallbackCount() >= target);
}

void playUntil (Rig& rig, double beat)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
    while (positionOf (rig.run ("transport.get")) < beat && std::chrono::steady_clock::now() < deadline)
        pumpMessageLoop (2);
    REQUIRE (positionOf (rig.run ("transport.get")) >= beat);
}

/** After a seek to `beat`: the reported position starts there and only grows, also when Tracktion's timer has passed
    on the loop (every 200 ms). */
void checkPlaysOnFrom (Rig& rig, double beat)
{
    waitForBlocks (rig);
    auto last = positionOf (rig.run ("transport.get"));
    CHECK (last >= beat);
    CHECK (last < beat + 1.5); // 0.75 s, for a busy machine
    int jumps = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds (500);
    while (std::chrono::steady_clock::now() < end)
    {
        pumpMessageLoop (2);
        const auto position = positionOf (rig.run ("transport.get"));
        jumps += position < last ? 1 : 0;
        last = position;
    }
    CHECK (jumps == 0);
    CHECK (last > beat + 0.2);
}

json loopParams (bool enabled, double start, double length)
{
    return {{"enabled", enabled}, {"start", start}, {"length", length}};
}
} // namespace

TEST_CASE ("T-198 AC1 a seek right after the loop is switched off during playback is not lost",
           "[transport][loop][realtime]")
{
    Rig rig;
    rig.import (rig.audioTrack(), rig.write (noise (1, 3.0, 1), "wav"), 20.0);
    rig.run ("transport.setLoop", loopParams (true, 0.0, 4.0));
    rig.run ("transport.play");
    playUntil (rig, 0.5);
    REQUIRE (playHeadOf (rig).isLooping());

    SECTION ("the position")
    {
        rig.run ("transport.setLoop", {{"enabled", false}});
        rig.run ("transport.setPosition", {{"position", 20.0}});
        checkPlaysOnFrom (rig, 20.0);
    }
    SECTION ("the sound")
    {
        const auto start = std::chrono::steady_clock::now();
        const auto played = rig.captureStart (9600,
                                              [&]
                                              {
                                                  rig.run ("transport.setLoop", {{"enabled", false}});
                                                  rig.run ("transport.setPosition", {{"position", 20.0}});
                                              });
        CHECK (millisecondsSince (start) < 5000.0); // a lost seek gets there after 8 s of playback
        // The first block after a jump: see the test of T-193 AC3.
        checkSame (played, rig.render (20 * samplesPerBeat, 9600), 256);
    }
}

TEST_CASE ("T-198 AC2 a seek right after a change of the loop range during playback is not lost",
           "[transport][loop][realtime]")
{
    struct Change
    {
        json loop;
        double seek;
    };
    const auto change = GENERATE (Change{loopParams (true, 16.0, 16.0), 20.0}, // behind the old loop
                                  Change{loopParams (true, 12.0, 20.0), 24.0}, // overlaps it
                                  Change{loopParams (true, 0.0, 8.0), 2.0},    // before it
                                  Change{loopParams (true, 0.0, 40.0), 30.0}); // around it
    CAPTURE (change.loop.dump(), change.seek);
    Rig rig;
    rig.run ("transport.setLoop", loopParams (true, 10.0, 4.0));
    rig.run ("transport.play");
    playUntil (rig, 10.5);

    rig.run ("transport.setLoop", change.loop);
    rig.run ("transport.setPosition", {{"position", change.seek}});
    checkPlaysOnFrom (rig, change.seek);
}

TEST_CASE ("T-198 AC2 a second seek to the same beat works after the loop has moved the playhead away",
           "[transport][loop][realtime]")
{
    Rig rig;
    rig.run ("transport.play");
    rig.run ("transport.setPosition", {{"position", 20.0}});
    waitForBlocks (rig);
    rig.run ("transport.setLoop", loopParams (true, 0.0, 4.0)); // playback goes to its start
    waitForBlocks (rig);
    CHECK (positionOf (rig.run ("transport.get")) < 4.0);
    rig.run ("transport.setLoop", {{"enabled", false}});
    rig.run ("transport.setPosition", {{"position", 20.0}});
    checkPlaysOnFrom (rig, 20.0);
}

TEST_CASE ("T-198 AC2 undo, redo and a failed batch give the play head the loop at once", "[transport][loop][realtime]")
{
    Rig rig;
    rig.run ("transport.setLoop", loopParams (true, 0.0, 4.0));
    rig.run ("transport.play");
    playUntil (rig, 0.5);
    const auto rangeInBeats = [&]
    {
        const auto range = playHeadOf (rig).getLoopRange();
        return std::pair{range.getStart() / samplesPerBeat, range.getEnd() / samplesPerBeat};
    };
    rig.run ("transport.setLoop", loopParams (true, 0.0, 8.0));
    CHECK (rangeInBeats() == std::pair<std::int64_t, std::int64_t>{0, 8});
    rig.run ("edit.undo");
    CHECK (rangeInBeats() == std::pair<std::int64_t, std::int64_t>{0, 4});
    rig.run ("edit.redo");
    CHECK (rangeInBeats() == std::pair<std::int64_t, std::int64_t>{0, 8});
    const auto failed = rig.dispatcher.dispatch (
        "edit.batch",
        {{"commands", json::array ({{{"method", "transport.setLoop"}, {"params", loopParams (true, 0.0, 16.0)}},
                                    {{"method", "track.delete"}, {"params", {{"trackId", "no such track"}}}}})}});
    REQUIRE_FALSE (failed.ok());
    CHECK (rangeInBeats() == std::pair<std::int64_t, std::int64_t>{0, 8});
}

TEST_CASE ("T-198 AC2 a tempo change, its undo and redo keep the playhead at its beat in the loop",
           "[transport][loop][realtime]")
{
    Rig rig;
    rig.run ("transport.setLoop", loopParams (true, 8.0, 8.0));
    rig.run ("transport.setPosition", {{"position", 12.0}});
    rig.run ("transport.play");
    playUntil (rig, 12.2);
    // At 60 BPM the loop is 8 to 16 s, behind the old one of 4 to 8 s.
    double last = 12.2;
    for (const auto& [method, params] :
         std::vector<std::pair<std::string, json>>{{"transport.setTempo", {{"tempoBpm", 60.0}}},
                                                   {"edit.undo", json::object()},
                                                   {"edit.redo", json::object()}})
    {
        CAPTURE (method);
        rig.run (method, params);
        waitForBlocks (rig);
        const auto position = positionOf (rig.run ("transport.get"));
        CHECK (position >= last);
        CHECK (position < last + 1.0);
        last = position;
    }
}

TEST_CASE ("T-198 AC2 playback outside a new loop goes on with the loop's first sample", "[transport][loop][realtime]")
{
    const auto from = GENERATE (2.0, 30.0); // before and behind the loop
    CAPTURE (from);
    Rig rig;
    rig.import (rig.audioTrack(), rig.write (noise (1, 1.0, 1), "wav"), 8.0);
    rig.run ("transport.setPosition", {{"position", from}});
    rig.run ("transport.play");
    playUntil (rig, from + 0.2);
    const auto played = rig.captureStart (9600, [&] { rig.run ("transport.setLoop", loopParams (true, 8.0, 4.0)); });
    const auto expected = rig.render (8 * samplesPerBeat, 9600);
    CHECK (samplesLost (played, expected) == 0);
    checkSame (played, expected, 256);
}

TEST_CASE ("T-198 AC2 switching the loop off while stopped leaves the playhead where it is",
           "[transport][loop][realtime]")
{
    Rig rig;
    rig.run ("transport.setLoop", loopParams (true, 0.0, 4.0));
    rig.run ("transport.play");
    playUntil (rig, 0.2);
    rig.run ("transport.pause");
    rig.run ("transport.setPosition", {{"position", 20.0}}); // the play head stays in the loop
    pumpMessageLoop (400);
    rig.run ("transport.setLoop", {{"enabled", false}});
    pumpMessageLoop (400);
    CHECK (std::abs (positionOf (rig.run ("transport.get")) - 20.0) < 1.0e-6);
}

TEST_CASE ("T-198 AC2 the stopped playhead does not move for a moment when the loop is switched off",
           "[transport][loop][realtime]")
{
    // Tracktion's timer reads a position that only an audio block updates: long blocks leave it the time to do so.
    Rig rig (2048);
    const bool playAtOnce = GENERATE (false, true);
    CAPTURE (playAtOnce);
    for (int i = 0; i < 6; ++i)
    {
        CAPTURE (i);
        rig.run ("transport.setLoop", loopParams (true, 0.0, 4.0));
        rig.run ("transport.setPosition", {{"position", 0.0}});
        rig.run ("transport.play");
        playUntil (rig, 0.2);
        rig.run ("transport.pause");
        rig.run ("transport.setPosition", {{"position", 20.0}});
        pumpMessageLoop (300); // the timer leaves the position alone for 200 ms after a seek
        rig.run ("transport.setLoop", {{"enabled", false}});

        double furthest = 0.0;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds (playAtOnce ? 30 : 300);
        while (std::chrono::steady_clock::now() < end)
        {
            pumpMessageLoop (1);
            furthest = std::max (furthest, std::abs (positionOf (rig.run ("transport.get")) - 20.0));
        }
        CHECK (furthest < 1.0e-6);
        if (playAtOnce)
        {
            rig.run ("transport.play");
            waitForBlocks (rig);
            const auto position = positionOf (rig.run ("transport.get"));
            CHECK (position >= 20.0);
            CHECK (position < 21.5);
            rig.run ("transport.pause");
        }
    }
}

TEST_CASE ("T-198 AC2 no audio block can run between a new loop and the seek that follows it",
           "[transport][loop][realtime]")
{
    // While the seek stores its position, another thread asks for the audio callback lock, as an audio block does.
    struct BlockDuringSeek final : juce::ValueTree::Listener
    {
        BlockDuringSeek (juce::ValueTree stateToWatch, juce::CriticalSection& callbackLock)
            : state (std::move (stateToWatch))
            , lock (callbackLock)
        {
            state.addListener (this);
        }
        ~BlockDuringSeek() override { state.removeListener (this); }

        void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override
        {
            if (tree != state || property != tracktion::IDs::position)
                return;
            ++seeks;
            std::thread block (
                [this]
                {
                    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds (100);
                    while (!entered && std::chrono::steady_clock::now() < end)
                    {
                        const juce::ScopedTryLock callback (lock);
                        entered = callback.isLocked();
                        if (!entered)
                            std::this_thread::sleep_for (std::chrono::milliseconds (1));
                    }
                });
            block.join();
        }

        juce::ValueTree state;
        juce::CriticalSection& lock;
        std::atomic<bool> entered{false};
        int seeks = 0;
    };

    Rig rig;
    rig.run ("transport.setLoop", loopParams (true, 0.0, 4.0));
    rig.run ("transport.play");
    playUntil (rig, 0.5);
    auto& transport = rig.edit().getTransport();
    // Not by command, which would give the play head the loop before the seek.
    transport.setLoopRange ({tracktion::TimePosition::fromSeconds (8.0), tracktion::TimePosition::fromSeconds (16.0)});
    {
        BlockDuringSeek block (transport.state,
                               rig.host.engine().getDeviceManager().deviceManager.getAudioCallbackLock());
        vibe::model::setPlayheadBeats (rig.edit(), 20.0);
        CHECK (block.seeks > 0);
        CHECK_FALSE (block.entered);
    }
    checkPlaysOnFrom (rig, 20.0);
}

TEST_CASE ("T-198 AC2 a new loop range reaches the play head only between two audio blocks",
           "[transport][loop][realtime]")
{
    // Changing the range reads the position of the play head and sets it again: a block in between would play twice.
    // Another thread is in the audio callback for a while. The play head must not change in that time.
    Rig rig;
    rig.run ("transport.setLoop", loopParams (true, 0.0, 16.0));
    rig.run ("transport.play");
    playUntil (rig, 0.5);
    const auto& playHead = playHeadOf (rig);
    const auto& lock = rig.host.engine().getDeviceManager().deviceManager.getAudioCallbackLock();
    std::atomic<bool> held{false};
    std::atomic<bool> changed{false};
    const auto holdCallback = [&]
    {
        const juce::ScopedLock callback (lock);
        const auto before = playHead.getLoopRange();
        held = true;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds (500);
        while (std::chrono::steady_clock::now() < end)
        {
            if (playHead.getLoopRange() != before)
                changed = true;
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
    };
    const auto whileHeld = [&] (const std::function<void()>& action)
    {
        std::thread block (holdCallback);
        while (!held)
            std::this_thread::yield();
        action();
        block.join();
    };

    SECTION ("Tracktion's timer has nothing left to change after the command")
    {
        rig.run ("transport.setLoop", loopParams (true, 0.0, 32.0));
        whileHeld ([] { pumpMessageLoop (400); }); // the timer passes on the loop every 200 ms
    }
    SECTION ("the change itself waits for the end of the block")
    {
        // Not by command: Tracktion's tempo map takes the lock for a moment before the loop is applied.
        rig.edit().getTransport().setLoopRange (
            {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (16.0)});
        whileHeld ([&] { vibe::model::applyLoopToPlayHead (rig.edit()); });
    }
    CHECK_FALSE (changed);
    CHECK (playHead.getLoopRange().getEnd() == 32 * samplesPerBeat);
}

TEST_CASE ("T-198 AC2 no audio block sounds twice or is lost while the loop range changes",
           "[transport][loop][realtime]")
{
    // A stress test of the whole. It does not force a block into the middle of a change and also passes without
    // applyLoopToPlayHead() or its lock; "a new loop range reaches the play head only between two audio blocks" guards
    // those.
    Rig rig (32); // the shortest blocks: most chances for a block in the middle of a change
    rig.import (rig.audioTrack(), rig.write (noise (1, 2.0, 5), "wav"), 0.0);
    rig.run ("transport.setLoop", loopParams (true, 0.0, 16.0));
    constexpr int length = 72000;
    const auto played =
        rig.captureStart (length,
                          [&]
                          {
                              rig.run ("transport.play");
                              for (int i = 0; i < 300; ++i)
                              {
                                  rig.run ("transport.setLoop", loopParams (i % 3 != 0, 0.0, 8.0 + i % 5));
                                  pumpMessageLoop (1);
                              }
                          });
    checkSame (played, rig.render (0, length), 256);
}
