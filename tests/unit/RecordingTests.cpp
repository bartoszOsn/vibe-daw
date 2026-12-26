// T-073: audio recording (transport.record, transport.stop finishing the take, transport.get recording).
// AC1: 2 s recorded from the test audio device correlate >= 0.99 with the source after alignment, start error <= 1 ms
//      (with and without simulated device latency: the compensation is tested, not only the zero-latency case).
// AC2: two armed audio tracks record in one take into two clips.
// AC3: the take survives save/open and is one undo step.
// AC4 (engine side): transport.get recording is active with a growing currentBeat while recording and inactive at once
//      after transport.stop; the notification rate is tested over RPC (tests/rpc/test_recording.py).
// Also: count-in, overwrite of existing clips, refusals, commands that finish the take first, and (ADR-104) a take
// surviving the graph rebuild caused by another track's input/arm/monitor change.
// T-108: partial recordings left by a crash (WAV repair; the crash itself is tested over RPC).
// T-102 x T-073: edit.undo during a recording with an open breakpoint gesture (take, then gesture split, then undo).
// T-107 x T-073: the same with an open value (fader) gesture.
// T-122 x T-073/T-074: grouping and ungrouping the recorded tracks during a take.
// T-136 x T-073: a sidechain source that is being recorded.
// T-123 x T-073: moving a recorded track into and out of a group, and deleting its group.

#include "support/AudioFixtures.h"
#include "support/ScopedLogCapture.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/Project.h"
#include "vibe/model/Recording.h"
#include "vibe/model/Transport.h"
#include "vibe/rpc/JsonRpc.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::AudioDeviceMode;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;

namespace
{
using Clock = std::chrono::steady_clock;

constexpr double sampleRate = 48000.0;
constexpr double secondsPerBeat = 0.5; // 120 BPM (project.new default)

bool waitFor (const std::function<bool()>& condition, double timeoutSeconds = 15.0)
{
    const auto start = Clock::now();
    while (!condition())
    {
        if (std::chrono::duration<double> (Clock::now() - start).count() > timeoutSeconds)
            return false;
        vibe::test::pumpMessageLoop (5);
    }
    return true;
}

json call (CommandDispatcher& dispatcher, const std::string& method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

json callExpectingError (CommandDispatcher& dispatcher, const std::string& method, const json& params,
                         ErrorCode expected)
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    return result.error().data;
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** Seeded white noise at -6 dBFS, an independent sequence per channel (so each test input has its own signal). */
juce::AudioBuffer<float> noise (double seconds, int channels, int seed)
{
    juce::Random random (seed);
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (seconds * sampleRate));
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample (ch, i, (random.nextFloat() * 2.0f - 1.0f) * 0.5f);
    return buffer;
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

/** Captures the device output from the first block after attaching, with the device stream sample it starts at.
    Audio thread: no allocation, locks or I/O. */
class OutputCapture final : public vibe::audio::OutputTap
{
public:
    explicit OutputCapture (int capacitySamples)
        : samples (2, capacitySamples)
    {
        samples.clear();
    }

    void outputBlock (std::int64_t streamSample, const float* const* channels, int numChannels,
                      int numSamples) noexcept override
    {
        const int start = written.load (std::memory_order_relaxed);
        if (start == 0)
            first.store (streamSample, std::memory_order_relaxed);
        const int todo = std::min (numSamples, samples.getNumSamples() - start);
        if (todo <= 0)
            return;
        for (int ch = 0; ch < std::min (numChannels, 2); ++ch)
            std::memcpy (samples.getWritePointer (ch, start), channels[ch],
                         sizeof (float) * static_cast<size_t> (todo));
        written.store (start + todo, std::memory_order_release);
    }

    [[nodiscard]] int samplesWritten() const noexcept { return written.load (std::memory_order_acquire); }
    [[nodiscard]] std::int64_t firstStreamSample() const noexcept { return first.load (std::memory_order_relaxed); }
    [[nodiscard]] const juce::AudioBuffer<float>& buffer() const noexcept { return samples; }

private:
    juce::AudioBuffer<float> samples;
    std::atomic<int> written{0};
    std::atomic<std::int64_t> first{-1};
};

/** An engine with the test audio device playing `source`, a project and helpers for the recording tests. */
struct RecordingRig
{
    /** `wakeGranularityUs` (T-116): coarse wake-ups of the test device's audio thread (SimulatedWakeGranularity);
        -1: the environment variable VIBE_TEST_WAKE_GRANULARITY_US (e.g. 15625 to run every recording test with
        Windows-like bursty audio blocks), else 0. */
    explicit RecordingRig (int inputLatency = 0, int outputLatency = 0, int seed = 7, double sourceSeconds = 3.0,
                           int bufferSize = 256, int wakeGranularityUs = -1)
        : source (noise (sourceSeconds, 2, seed))
        , sourceFile (writeSource (files, source))
        , host (options (settings, sourceFile, inputLatency, outputLatency, bufferSize, wakeGranularityUs))
        , dispatcher (host.engine())
    {
        REQUIRE (host.audioDeviceError().empty());
        call (dispatcher, "project.new");
        settleDevices();
    }

    /** Tracktion rebuilds its device lists asynchronously after start-up (MIDI rescan with the test MIDI input); a
        rebuild discards a recording in progress (Recording.h), so the tests start recording only after it. Settled
        is Tracktion's own state (T-110), not a time: its MIDI update ran (the test MIDI input is listed) and asks for
        no other one (it applied the stored default MIDI devices: when it picks a default itself it stores it and
        updates again), and its pending wave device-list rebuild has run. */
    void settleDevices()
    {
        const auto id = vibe::audio::testMidiInputDeviceId().toStdString();
        auto& devices = host.engine().getDeviceManager();
        auto& storage = host.engine().getPropertyStorage();
        REQUIRE (waitFor (
            [&]
            {
                const auto list = call (dispatcher, "midi.listInputs");
                return std::any_of (list.at ("inputs").begin(), list.at ("inputs").end(),
                                    [&] (const json& input) { return input.at ("id") == id; }) &&
                       devices.getDefaultMidiInDeviceID() ==
                           storage.getProperty (tracktion::SettingID::defaultMidiInDevice).toString() &&
                       devices.getDefaultMidiOutDeviceID() ==
                           storage.getProperty (tracktion::SettingID::defaultMidiOutDevice).toString();
            }));
        devices.dispatchPendingUpdates();
    }

    static juce::File writeSource (const vibe::test::TempDir& dir, const juce::AudioBuffer<float>& signal)
    {
        auto file = dir.file ("source.wav");
        REQUIRE (vibe::test::writeWav (file, signal, sampleRate, 32));
        return file;
    }

    static vibe::EngineHostOptions options (const vibe::test::TempDir& settingsDir, const juce::File& input, int in,
                                            int out, int bufferSize, int wakeGranularityUs)
    {
        if (wakeGranularityUs < 0)
            wakeGranularityUs =
                juce::SystemStats::getEnvironmentVariable ("VIBE_TEST_WAKE_GRANULARITY_US", "0").getIntValue();
        vibe::EngineHostOptions result;
        result.applicationName = "VibeDAWTests";
        result.settingsDirectory = settingsDir.path();
        result.audioDevice = AudioDeviceMode::test;
        result.testAudioInputFile = input;
        result.sampleRate = sampleRate;
        result.bufferSize = bufferSize;
        result.testInputLatencySamples = in;
        result.testOutputLatencySamples = out;
        result.testDeviceWakeGranularityMicroseconds = std::max (0, wakeGranularityUs);
        return result;
    }

    /** An audio track recording `channels` (monitor off: the input never reaches the master output). */
    std::string armedTrack (const json& channels)
    {
        const auto id =
            call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        call (dispatcher, "track.setInput", {{"trackId", id}, {"audioChannels", channels}});
        call (dispatcher, "track.setMonitor", {{"trackId", id}, {"monitor", "off"}});
        call (dispatcher, "track.setArmed", {{"trackId", id}, {"armed", true}});
        return id;
    }

    /** A track with a one-sample impulse clip at `beat`: marks where that timeline time is in the device output. */
    void markerAt (double beat)
    {
        juce::AudioBuffer<float> impulse (1, 4800);
        impulse.clear();
        impulse.setSample (0, 0, 1.0f);
        const auto file = files.file ("impulse.wav");
        REQUIRE (vibe::test::writeWav (file, impulse, sampleRate, 32));
        const auto id =
            call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        call (dispatcher, "clip.importAudio", {{"trackId", id}, {"filePath", pathOf (file)}, {"start", beat}});
    }

    json transport() { return call (dispatcher, "transport.get"); }

    /** Records from `fromBeat` for `beats` beats of the take (after any count-in) and stops. */
    json recordFor (double fromBeat, double beats, const std::function<void()>& whileRecording = {})
    {
        call (dispatcher, "transport.setPosition", {{"position", fromBeat}});
        const auto started = call (dispatcher, "transport.record");
        REQUIRE (started.at ("recording").at ("active") == true);
        if (whileRecording)
        {
            auto& transport = dispatcher.context().project()->edit().getTransport();
            REQUIRE (waitFor ([&] { return transport.isRecording(); }));
            whileRecording();
        }
        const auto start = started.at ("recording").at ("startBeat").get<double>();
        REQUIRE (
            waitFor ([&] { return transport().at ("recording").at ("currentBeat").get<double>() >= start + beats; }));
        return call (dispatcher, "transport.stop");
    }

    json project() { return call (dispatcher, "project.get"); }

    std::vector<json> clipsOf (const std::string& trackId)
    {
        const auto snapshot = project(); // keep the result alive while iterating
        for (const auto& track : snapshot.at ("tracks"))
            if (track.at ("id") == trackId)
                return track.at ("clips").get<std::vector<json>>();
        FAIL ("no track " << trackId << " in " << snapshot.dump());
        return {};
    }

    juce::File audioFileOf (const json& clip)
    {
        return dispatcher.context().project()->audioRoot().getChildFile (clip.at ("audioFile").get<std::string>());
    }

    vibe::audio::NullRealtimeAudioIODevice& device()
    {
        auto* device =
            vibe::audio::asNullRealtimeDevice (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice());
        REQUIRE (device != nullptr);
        return *device;
    }

    /** T-112: the device's and Tracktion's view of the audio thread, for failure messages. */
    std::string deviceReport()
    {
        auto& devices = host.engine().getDeviceManager();
        std::ostringstream text;
        text << "device: " << device().getCallbackCount() << " callbacks, " << device().getOverrunCount()
             << " overruns, " << device().getResyncCount() << " resyncs; JUCE load "
             << devices.deviceManager.getCpuUsage() << ", xruns " << devices.deviceManager.getXRunCount()
             << "; Tracktion CPU usage " << devices.getCpuUsage();
        return text.str();
    }

    /** T-116: how the last record start went (PlaybackController::lastRecordStart), for failure messages. */
    std::string recordStartReport() { return dispatcher.context().project()->playback().lastRecordStart().describe(); }

    juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::test::TempDir files;
    juce::AudioBuffer<float> source;
    juce::File sourceFile;
    vibe::EngineHost host;
    CommandDispatcher dispatcher;
};

/** Detaches a tap when it goes out of scope. */
struct ScopedTap
{
    ScopedTap (vibe::audio::NullRealtimeAudioIODevice& d, vibe::audio::OutputTap& tap)
        : device (d)
    {
        device.setOutputTap (&tap);
    }
    ~ScopedTap() { device.setOutputTap (nullptr); }
    ScopedTap (const ScopedTap&) = delete;
    ScopedTap& operator= (const ScopedTap&) = delete;

    vibe::audio::NullRealtimeAudioIODevice& device;
};

struct Alignment
{
    int lag = 0;              ///< samples the recording is late (+) or early (-) against the expectation
    double correlation = 0.0; ///< normalised correlation at that lag
};

/** Best alignment of `recorded` (channel 0, samples [margin, length - margin)) against `source` channel
    `sourceChannel`, where recorded sample k is expected to be source sample (expectedStart + k) mod length; lags
    within +-maxLag are searched. */
Alignment align (const juce::AudioBuffer<float>& recorded, const juce::AudioBuffer<float>& source, int sourceChannel,
                 std::int64_t expectedStart, int maxLag = 960, int margin = 3000)
{
    const auto length = static_cast<std::int64_t> (source.getNumSamples());
    const auto* rec = recorded.getReadPointer (0);
    const auto* src = source.getReadPointer (sourceChannel);
    const int count = recorded.getNumSamples();
    REQUIRE (count > 2 * margin);

    Alignment best{0, -2.0};
    for (int lag = -maxLag; lag <= maxLag; ++lag)
    {
        double dot = 0.0, recEnergy = 0.0, srcEnergy = 0.0;
        for (int k = margin; k < count - margin; ++k)
        {
            auto index = (expectedStart + k - lag) % length;
            if (index < 0)
                index += length;
            const double r = rec[k];
            const double s = src[index];
            dot += r * s;
            recEnergy += r * r;
            srcEnergy += s * s;
        }
        const auto correlation = recEnergy > 0.0 && srcEnergy > 0.0 ? dot / std::sqrt (recEnergy * srcEnergy) : 0.0;
        if (correlation > best.correlation)
            best = {lag, correlation};
    }
    return best;
}

/** Where in `source` (channel `sourceChannel`) the recording starts, found from a short window: the expectedStart
    for align() when the timing is unknown. */
std::int64_t findSourceStart (const juce::AudioBuffer<float>& recorded, const juce::AudioBuffer<float>& source,
                              int sourceChannel, int windowStart = 3000, int window = 512)
{
    REQUIRE (recorded.getNumSamples() > windowStart + window);
    const auto length = source.getNumSamples();
    const auto* rec = recorded.getReadPointer (0, windowStart);
    const auto* src = source.getReadPointer (sourceChannel);
    double bestDot = -1.0e30;
    int best = 0;
    for (int position = 0; position < length; ++position)
    {
        double dot = 0.0;
        for (int k = 0; k < window; ++k)
            dot += static_cast<double> (rec[k]) * src[(position + k) % length];
        if (dot > bestDot)
        {
            bestDot = dot;
            best = position;
        }
    }
    return best - windowStart;
}

/** T-112: a description of what a take holds, for failure messages (computed only when a check fails): length, peak
    and RMS per channel, the correlation with each source channel from its best start (which input it holds), and
    where its content jumps against the source (segments of 0.1 s whose source offset differs from the segment
    before: dropped or repeated input, silence). */
std::string describeTake (const juce::AudioBuffer<float>& take, const juce::AudioBuffer<float>& source)
{
    std::ostringstream text;
    const auto count = take.getNumSamples();
    text << "take: " << take.getNumChannels() << " ch, " << count << " samples (" << count / sampleRate << " s)";
    for (int ch = 0; ch < take.getNumChannels(); ++ch)
    {
        const auto peak = take.getMagnitude (ch, 0, count);
        const auto rms = take.getRMSLevel (ch, 0, count);
        text << "; ch" << ch << " peak " << juce::Decibels::gainToDecibels (peak, -200.0f) << " dBFS rms "
             << juce::Decibels::gainToDecibels (rms, -200.0f) << " dBFS";
    }
    constexpr int window = 256;
    constexpr int segment = 4800;
    if (count <= 3000 + window)
        return text.str();

    for (int ch = 0; ch < source.getNumChannels(); ++ch)
    {
        const auto start = findSourceStart (take, source, ch, 3000, window);
        text << "; vs source ch" << ch << ": start " << start << " corr "
             << align (take, source, ch, start, 2).correlation;
    }

    // Source offset of each segment of channel 0 (vs source channel 0); a full search only where the previous
    // offset no longer fits, at most maxSearches times.
    const auto length = source.getNumSamples();
    const auto* rec = take.getReadPointer (0);
    const auto* src = source.getReadPointer (0);
    const auto fits = [&] (int from, std::int64_t offset)
    {
        double dot = 0.0, recEnergy = 0.0, srcEnergy = 0.0;
        for (int k = from; k < from + window; ++k)
        {
            auto index = (k + offset) % length;
            if (index < 0)
                index += length;
            dot += static_cast<double> (rec[k]) * src[index];
            recEnergy += static_cast<double> (rec[k]) * rec[k];
            srcEnergy += static_cast<double> (src[index]) * src[index];
        }
        return recEnergy > 0.0 && srcEnergy > 0.0 && dot / std::sqrt (recEnergy * srcEnergy) > 0.9;
    };
    constexpr int maxSearches = 12;
    int searches = 0;
    std::optional<std::int64_t> offset;
    text << "; segments (0.1 s) where the source offset changes:";
    bool any = false;
    for (int from = 0; from + window <= count && searches < maxSearches; from += segment)
    {
        if (take.getMagnitude (0, from, window) < 1.0e-6f)
        {
            if (offset.has_value() || from == 0)
                text << " [" << from << ": silence]";
            offset.reset();
            any = true;
            continue;
        }
        if (offset.has_value() && fits (from, *offset))
            continue;
        ++searches;
        const auto found = findSourceStart (take, source, 0, from, window);
        text << " [" << from << ": offset " << found;
        if (offset.has_value())
            text << " (" << (found - *offset >= 0 ? "+" : "") << found - *offset << ")";
        text << (fits (from, found) ? "" : " no match") << "]";
        offset = found;
        any = true;
    }
    if (!any)
        text << " none";
    return text.str();
}

/** T-112: checks that `take` (channel 0) is one contiguous stretch of `source` channel `sourceChannel` (correlation
    >= 0.99 from its best start, lags within +-2 samples) and describes the take and the device if not. */
void checkContiguousTake (const juce::AudioBuffer<float>& take, const juce::AudioBuffer<float>& source,
                          int sourceChannel, const std::string& deviceReport)
{
    const auto match = align (take, source, sourceChannel, findSourceStart (take, source, sourceChannel), 2);
    const auto details = match.correlation < 0.99 ? describeTake (take, source) + "\n" + deviceReport : std::string();
    INFO ("lag " << match.lag << " corr " << match.correlation << "\n" << details);
    CHECK (match.correlation >= 0.99);
}

/** Device stream sample at which the output of the marker's timeline time was written: the impulse in the capture. */
std::int64_t markerStreamSample (const OutputCapture& capture)
{
    const auto* left = capture.buffer().getReadPointer (0);
    for (int i = 0; i < capture.samplesWritten(); ++i)
        if (std::abs (left[i]) > 0.2f)
            return capture.firstStreamSample() + i;
    FAIL ("the marker impulse is not in the output");
    return -1;
}

/** AC1 (correlation and start error) of a take against the marker in `capture`. T-116: the failure message always
    says how the record start went (waits, start posts, stream time vs play head) and what the device did, and
    describes the take when it does not match the source. */
void checkTakeAlignment (RecordingRig& rig, const juce::AudioBuffer<float>& recorded, const OutputCapture& capture,
                         double clipStart, double markerBeat)
{
    // The source sample that was being played (heard) when the output of timeline time clipStart was written.
    const auto marker = markerStreamSample (capture);
    const auto expectedStart = marker + std::llround ((clipStart - markerBeat) * secondsPerBeat * sampleRate);
    const auto result = align (recorded, rig.source, 0, expectedStart);
    const auto details = result.correlation < 0.99 ? describeTake (recorded, rig.source) + "\n" : std::string();
    INFO ("best lag " << result.lag << " samples, correlation " << result.correlation << "\n"
                      << details << rig.recordStartReport() << "\n"
                      << rig.deviceReport() << "; marker at stream sample " << marker);
    CHECK (result.correlation >= 0.99);
    CHECK (std::abs (result.lag) <= static_cast<int> (0.001 * sampleRate)); // start error of the audio <= 1 ms
}

/** Records 2 s on one track with a marker and checks AC1 (correlation and start error). */
void checkRecordingAlignment (RecordingRig& rig, const std::function<void()>& beforeRecording = {},
                              const std::function<void()>& whileRecording = {})
{
    constexpr double markerBeat = 4.0; // 2 s
    constexpr double startBeat = 2.0;  // 1 s
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    rig.markerAt (markerBeat);
    if (beforeRecording)
        beforeRecording();

    OutputCapture capture (static_cast<int> (10 * sampleRate));
    const ScopedTap tap (rig.device(), capture);
    const auto stopped = rig.recordFor (startBeat, 4.0, whileRecording); // 4 beats = 2 s
    CHECK (stopped.at ("recording").at ("active") == false);

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    const auto& clip = clips.front();
    const auto clipStart = clip.at ("start").get<double>();
    INFO ("clip " << clip.dump());
    // Start error of the clip on the timeline: <= 1 ms.
    CHECK (std::abs (clipStart - startBeat) * secondsPerBeat <= 0.001);
    CHECK (clip.at ("length").get<double>() >= 4.0 - 0.05);
    CHECK (clip.at ("offset") == 0.0);

    const auto recorded = readAll (rig.audioFileOf (clip));
    CHECK (recorded.getNumChannels() == 1);
    CHECK (recorded.getNumSamples() >= static_cast<int> (1.95 * sampleRate));
    checkTakeAlignment (rig, recorded, capture, clipStart, markerBeat);
}
} // namespace

TEST_CASE ("T-073 AC1 recording 2 s from the test audio device correlates >= 0.99 with the source, start error <= 1 ms",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    checkRecordingAlignment (rig);
}

TEST_CASE ("T-073 AC1 recording compensates the device input and output latency", "[recording][realtime][testdevices]")
{
    // 5 ms input + 10 ms output latency, reported by the device and simulated (the input arrives 15 ms late).
    RecordingRig rig (240, 480);
    REQUIRE (rig.device().getInputLatencyInSamples() == 240);
    REQUIRE (rig.device().getOutputLatencyInSamples() == 480);
    checkRecordingAlignment (rig);
}

namespace
{
/** Forwards to `capture` and, once stall() was called, keeps the audio thread asleep for `holdFor` after its next
    block (outside the device's callback lock): no audio block runs meanwhile, as on a loaded machine. Test only. */
class StallingTap final : public vibe::audio::OutputTap
{
public:
    StallingTap (OutputCapture& captureTo, std::chrono::milliseconds holdFor)
        : capture (captureTo)
        , hold (holdFor)
    {
    }

    void outputBlock (std::int64_t streamSample, const float* const* channels, int numChannels,
                      int numSamples) noexcept override
    {
        capture.outputBlock (streamSample, channels, numChannels, numSamples);
        if (requested.exchange (false))
        {
            stalling.store (true);
            std::this_thread::sleep_for (hold);
            stalling.store (false);
        }
    }

    /** Returns once the audio thread sleeps. */
    void stall()
    {
        requested.store (true);
        while (!stalling.load())
            std::this_thread::yield();
    }

private:
    OutputCapture& capture;
    std::chrono::milliseconds hold;
    std::atomic<bool> requested{false};
    std::atomic<bool> stalling{false};
};
} // namespace

TEST_CASE ("T-110 a take is not a block early when no audio block runs while Tracktion starts recording",
           "[recording][realtime][testdevices]")
{
    // Windows CI: "best lag -256 samples" (one block, correlation 1). Tracktion's performRecord() posts the start
    // position to the play head and waits for one audio block (at most 100 ms); if that block does not apply it, the
    // play head starts from its old stopped position and maps the first input block to it: the take is one block
    // early. Here the audio thread runs no block for 150 ms from just before transport.setPosition; Tracktion's wait
    // gives up first. PlaybackController::record() puts the play head at the record position itself first and waits
    // (up to 200 ms) until the audio thread has applied it.
    RecordingRig rig (240, 480);
    constexpr double markerBeat = 4.0;
    constexpr double startBeat = 2.0;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    rig.markerAt (markerBeat);
    OutputCapture capture (static_cast<int> (10 * sampleRate));
    StallingTap stalling (capture, std::chrono::milliseconds (150));
    const ScopedTap tap (rig.device(), stalling);
    {
        stalling.stall();
        call (rig.dispatcher, "transport.setPosition", {{"position", startBeat}});
        REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("active") == true);
        // The deferred start (Recorder -> Tracktion's record()) runs while the audio thread is stalled.
        auto& transport = rig.dispatcher.context().project()->edit().getTransport();
        REQUIRE (waitFor ([&] { return transport.isRecording(); }, 0.1));
    }
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 8.0; }));
    call (rig.dispatcher, "transport.stop");

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    const auto clipStart = clips[0].at ("start").get<double>();
    INFO ("clip " << clips[0].dump());
    CHECK (std::abs (clipStart - startBeat) * secondsPerBeat <= 0.001);
    checkTakeAlignment (rig, readAll (rig.audioFileOf (clips[0])), capture, clipStart, markerBeat);
}

TEST_CASE ("T-110 the deferred record start returns only once the audio thread has started the play head",
           "[recording][realtime][testdevices]")
{
    // Windows CI: a take (with a count-in) ended at once. performRecord() only posts the play; while the audio thread
    // starts the play head it reports neither pending nor playing, and a transport timer running then (Tracktion's,
    // or PlaybackController::keepPlaying(), which every transport.get also calls) took it for a stop and ended the
    // take. Nothing on the message thread may run before the play head runs: checked by a message posted right
    // behind the deferred start.
    RecordingRig rig;
    rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "transport.setMetronome", {{"countInBars", 1}});
    for (int take = 0; take < 3; ++take)
    {
        call (rig.dispatcher, "transport.setPosition", {{"position", 4.0}});
        REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("active") == true);
        std::optional<bool> runningRightAfter;
        juce::MessageManager::callAsync (
            [&]
            {
                auto* context = rig.dispatcher.context().project()->edit().getTransport().getCurrentPlaybackContext();
                runningRightAfter = context != nullptr && context->isPlaying() && !context->isPlayPending();
            });
        REQUIRE (waitFor ([&] { return runningRightAfter.has_value(); }));
        CHECK (*runningRightAfter);
        CHECK (rig.transport().at ("recording").at ("active") == true);
        call (rig.dispatcher, "transport.stop");
    }
}

TEST_CASE ("T-110 a take is not a block early when the playback context was created a block behind the device",
           "[recording][realtime][testdevices]")
{
    // Windows CI: "best lag -256 samples" (one block). Tracktion's DeviceManager::addContext reads the device stream
    // time under its context lock, but the audio thread advances it after releasing that lock; a context created in
    // between maps every input block one block early for its whole life. This puts the context in exactly that
    // state (its next block's reference range starting at that block's stream time instead of one block later);
    // the recording must still be aligned (Recorder: syncPlaybackContextToDevice before record()).
    RecordingRig rig (240, 480);
    checkRecordingAlignment (rig,
                             [&]
                             {
                                 auto& edit = rig.dispatcher.context().project()->edit();
                                 auto* context = edit.getTransport().getCurrentPlaybackContext();
                                 REQUIRE (context != nullptr); // allocated for the armed input (TrackInputSync)
                                 auto& devices = rig.host.engine().getDeviceManager();
                                 const auto block = devices.getBlockSize() / devices.getSampleRate();
                                 const juce::ScopedLock audioCallback (devices.deviceManager.getAudioCallbackLock());
                                 const auto staleStreamTime = devices.getCurrentStreamTime() - block;
                                 context->resyncToGlobalStreamTime ({staleStreamTime, staleStreamTime + block},
                                                                    devices.getSampleRate());
                             });
}

namespace
{
/** T-116: an input consumer of a wave input device instance that, once armed, keeps the audio thread asleep inside
    Tracktion's block: after the block's posted play was dispatched and before its posted position is applied
    (DeviceManager: contexts' nextBlockStarted, then the wave inputs and their consumers, then fillNextNodeBlock).
    Test only. */
class InBlockStaller final : public tracktion::InputDeviceInstance::Consumer
{
public:
    explicit InBlockStaller (std::chrono::milliseconds holdFor)
        : hold (holdFor)
    {
    }

    void acceptInputBuffer (choc::buffer::ChannelArrayView<float>) override
    {
        if (requested.exchange (false))
        {
            stalling.store (true);
            std::this_thread::sleep_for (hold);
            stalling.store (false);
            stalls.fetch_add (1);
        }
    }

    /** Asks the audio thread to sleep at its next block; true once it does (false after `timeout`). */
    bool stall (std::chrono::milliseconds timeout)
    {
        requested.store (true);
        const auto deadline = Clock::now() + timeout;
        while (!stalling.load())
        {
            if (Clock::now() > deadline)
                return false;
            std::this_thread::yield();
        }
        return true;
    }

    [[nodiscard]] int stallCount() const noexcept { return stalls.load(); }

private:
    std::chrono::milliseconds hold;
    std::atomic<bool> requested{false};
    std::atomic<bool> stalling{false};
    std::atomic<int> stalls{0};
};

/** T-116: at the take start (recordingAboutToStart, inside Tracktion's performRecord() just before its final start
    position and play posts) attaches an InBlockStaller to the recording input and makes the audio thread sleep inside
    its block, so the posts land there, as they can by chance on a loaded machine (Windows CI). Runs through
    PlaybackController's test hook, i.e. before record()'s guard takes the audio callback lock: the guard then has to
    wait for the stalled block to end. */
struct StallAtRecordStart final
{
    StallAtRecordStart (vibe::model::PlaybackController& playbackToWatch, std::chrono::milliseconds holdFor)
        : playback (playbackToWatch)
        , staller (holdFor)
    {
        playback.setRecordStartHookForTesting ([this] (tracktion::InputDeviceInstance& instance)
                                               { recordingAboutToStart (instance); });
    }

    ~StallAtRecordStart()
    {
        playback.setRecordStartHookForTesting ({});
        detach();
    }

    StallAtRecordStart (const StallAtRecordStart&) = delete;
    StallAtRecordStart& operator= (const StallAtRecordStart&) = delete;

    void recordingAboutToStart (tracktion::InputDeviceInstance& instance)
    {
        if (input != nullptr)
            return;
        input = &instance;
        input->addConsumer (&staller);
        stalledInBlock = staller.stall (std::chrono::milliseconds (200));
    }

    /** Message thread, while the take runs (the instance exists while it records). */
    void detach()
    {
        if (input != nullptr)
            input->removeConsumer (&staller);
        input = nullptr;
    }

    vibe::model::PlaybackController& playback;
    InBlockStaller staller;
    tracktion::InputDeviceInstance* input = nullptr;
    bool stalledInBlock = false;
};
} // namespace

TEST_CASE ("T-116 a take is not a block early when Tracktion posts the record start while the audio thread is inside "
           "a block",
           "[recording][realtime][testdevices]")
{
    // Windows CI: "best lag -256 samples" (one block, correlation 1) after T-110. performRecord() ends with
    // postPosition (start) and postPlay. The audio thread starts a posted play at the beginning of a block and applies
    // a posted position after the inputs took the block. If both posts land between those two points, the position
    // is applied in that block and the play in the next: the play head then runs on from the start position
    // without the restart Tracktion's take placement relies on, and the take is one block early. Here the audio
    // thread sleeps at exactly that point when the guard engages, so without the guard the posts land inside that
    // block. PlaybackController::record() takes the audio callback lock (waiting for the stalled block to end) and
    // holds it around them, so they reach the audio thread between blocks.
    RecordingRig rig (240, 480);
    auto& playback = rig.dispatcher.context().project()->playback();
    std::unique_ptr<StallAtRecordStart> stall;
    checkRecordingAlignment (
        rig, [&] { stall = std::make_unique<StallAtRecordStart> (playback, std::chrono::milliseconds (30)); },
        [&]
        {
            REQUIRE (stall != nullptr);
            INFO (rig.recordStartReport());
            CHECK (stall->input != nullptr);
            // The audio thread was asleep inside a block when the guard engaged: engage() waited for that block.
            CHECK (stall->stalledInBlock);
            CHECK (stall->staller.stallCount() == 1);
            const auto& report = playback.lastRecordStart();
            CHECK (report.startPostsGuarded);
            CHECK (std::abs (report.startSyncBlocks() - 1.0) < 1.0e-9);
            stall->detach();
        });
}

TEST_CASE ("T-116 recording stays aligned with Windows-like bursty audio blocks (15.6 ms timer)",
           "[recording][realtime][testdevices]")
{
    // On Windows the null/test device thread sleeps with the default ~15.6 ms timer, so 256-sample blocks (5.3 ms)
    // arrive three at a time back-to-back. The test device emulates that here.
    RecordingRig rig (240, 480, 7, 3.0, 256, 15625);
    checkRecordingAlignment (rig);
    const auto& report = rig.dispatcher.context().project()->playback().lastRecordStart();
    INFO (rig.recordStartReport());
    CHECK (report.startPostsGuarded);
    CHECK_FALSE (report.placeWaitTimedOut);
    CHECK_FALSE (report.playWaitTimedOut);
    CHECK (std::abs (report.contextOffsetBlocks()) < 1.0e-9);
    CHECK (std::abs (report.startSyncBlocks() - 1.0) < 1.0e-9);
}

TEST_CASE ("T-116 the test device wakes only on multiples of its simulated timer granularity",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig (0, 0, 7, 3.0, 256, 15625);
    auto& device = rig.device();
    // Over ~0.5 s: about as many blocks as in real time, delivered in bursts (several blocks per wake-up).
    std::vector<std::uint64_t> counts;
    const auto start = Clock::now();
    while (Clock::now() - start < std::chrono::milliseconds (500))
    {
        counts.push_back (device.getCallbackCount());
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }
    const auto blocks = counts.back() - counts.front();
    INFO ("blocks " << blocks << " in 0.5 s");
    CHECK (blocks >= 50);
    CHECK (blocks <= 110);
    std::uint64_t biggestStep = 0;
    for (std::size_t i = 1; i < counts.size(); ++i)
        biggestStep = std::max (biggestStep, counts[i] - counts[i - 1]);
    CHECK (biggestStep >= 2);
}

TEST_CASE ("T-073 AC2 two armed audio tracks record in one take into two clips", "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto left = rig.armedTrack (json::array ({"Test In 1"}));
    const auto right = rig.armedTrack (json::array ({"Test In 2"}));
    const auto historyBefore = call (rig.dispatcher, "edit.getHistory");

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    const auto started = call (rig.dispatcher, "transport.record");
    CHECK (started.at ("recording").at ("trackIds") == json::array ({left, right}));
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 4.0; }));
    call (rig.dispatcher, "transport.stop");

    const auto leftClips = rig.clipsOf (left);
    const auto rightClips = rig.clipsOf (right);
    REQUIRE (leftClips.size() == 1);
    REQUIRE (rightClips.size() == 1);
    CHECK (leftClips[0].at ("start") == rightClips[0].at ("start"));
    CHECK (leftClips[0].at ("length") == rightClips[0].at ("length"));
    CHECK (leftClips[0].at ("audioFile") != rightClips[0].at ("audioFile"));

    // Each clip holds its own input: the same alignment against its source channel, and not the other one.
    const auto leftAudio = readAll (rig.audioFileOf (leftClips[0]));
    const auto rightAudio = readAll (rig.audioFileOf (rightClips[0]));
    const auto start = findSourceStart (leftAudio, rig.source, 0);
    const auto leftMatch = align (leftAudio, rig.source, 0, start, 2);
    INFO ("left lag " << leftMatch.lag << " corr " << leftMatch.correlation);
    REQUIRE (leftMatch.correlation >= 0.99);
    // Same start (one take), the other input.
    const auto rightMatch = align (rightAudio, rig.source, 1, start - leftMatch.lag, 0);
    CHECK (rightMatch.correlation >= 0.99);
    CHECK (align (rightAudio, rig.source, 0, start - leftMatch.lag, 0).correlation < 0.1);

    // One take = one undo step that removes both clips.
    const auto history = call (rig.dispatcher, "edit.getHistory");
    CHECK (history.at ("undoDescription") == "transport.record");
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (left).empty());
    CHECK (rig.clipsOf (right).empty());
    const auto historyAfter = call (rig.dispatcher, "edit.getHistory");
    CHECK (historyAfter.at ("undoDescription") == historyBefore.at ("undoDescription"));
    CHECK (historyAfter.at ("redoDescription") == "transport.record");
}

TEST_CASE ("T-073 AC3 a take survives save and open and is undoable and redoable as one step",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1", "Test In 2"})); // stereo
    rig.recordFor (1.0, 2.0);

    auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    const auto take = clips.front();
    const auto audioFile = take.at ("audioFile").get<std::string>();
    INFO (take.dump());
    // Stored like an imported file: content-addressed WAV in the (staging) store, no temporary file left.
    CHECK (juce::String (audioFile).matchesWildcard ("audio/????????????????????????????????????????????????????????"
                                                     "????????.wav",
                                                     false));
    const auto staged = rig.audioFileOf (take);
    REQUIRE (staged.existsAsFile());
    CHECK (readAll (staged).getNumChannels() == 2);
    CHECK (staged.getParentDirectory().findChildFiles (juce::File::findFiles, false, "recording*").isEmpty());
    CHECK (call (rig.dispatcher, "project.get").at ("dirty") == true);

    // Undo removes the take in one step, redo brings it back.
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).empty());
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "transport.record");
    REQUIRE (rig.clipsOf (track).size() == 1);
    CHECK (rig.clipsOf (track).front() == take);

    // Save (the staged file is copied into the project) and open again.
    const auto folder = rig.files.file ("Song.vibe");
    call (rig.dispatcher, "project.save", {{"path", pathOf (folder)}});
    const auto saved = folder.getChildFile (audioFile);
    REQUIRE (saved.existsAsFile());
    const auto content = readAll (staged);
    call (rig.dispatcher, "project.new");
    call (rig.dispatcher, "project.open", {{"path", pathOf (folder)}});
    clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    CHECK (clips.front() == take);
    const auto reopened = readAll (rig.audioFileOf (clips.front()));
    REQUIRE (reopened.getNumSamples() == content.getNumSamples());
    CHECK (std::memcmp (reopened.getReadPointer (1), content.getReadPointer (1),
                        sizeof (float) * static_cast<size_t> (content.getNumSamples())) == 0);

    // Recording into the saved project stores the file in its own audio folder directly.
    call (rig.dispatcher, "track.setArmed", {{"trackId", track}, {"armed", true}}); // arm is not saved
    rig.recordFor (6.0, 1.0);
    clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 2);
    CHECK (folder.getChildFile (clips.back().at ("audioFile").get<std::string>()).existsAsFile());
    CHECK (folder.getChildFile ("audio").findChildFiles (juce::File::findFiles, false, "recording*").isEmpty());
}

TEST_CASE ("T-073 AC4 transport.get reports the recording with a growing currentBeat; it ends at once on stop",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    const auto idle = rig.transport().at ("recording");
    CHECK (idle == json::parse (R"({"active":false,"trackIds":[]})"));

    call (rig.dispatcher, "transport.setPosition", {{"position", 1.0}});
    const auto started = call (rig.dispatcher, "transport.record").at ("recording");
    CHECK (started.at ("active") == true);
    CHECK (started.at ("startBeat") == 1.0);
    CHECK (started.at ("trackIds") == json::array ({track}));

    double previous = -1.0e9;
    int samples = 0;
    const auto until = Clock::now() + std::chrono::seconds (2);
    while (Clock::now() < until)
    {
        const auto recording = rig.transport().at ("recording");
        REQUIRE (recording.at ("active") == true);
        const auto current = recording.at ("currentBeat").get<double>();
        CHECK (current >= previous);
        previous = current;
        ++samples;
        vibe::test::pumpMessageLoop (50);
    }
    CHECK (previous > 1.0 + 3.0);
    CHECK (samples >= 20);

    const auto stopped = call (rig.dispatcher, "transport.stop");
    CHECK (stopped.at ("recording") == idle);
    CHECK (rig.transport().at ("recording") == idle);
    CHECK (stopped.at ("playing") == false);
}

TEST_CASE ("T-073 with a count-in the take starts at the record position after the count-in bars",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "transport.setMetronome", {{"countInBars", 1}});
    call (rig.dispatcher, "transport.setPosition", {{"position", 4.0}});
    const auto started = call (rig.dispatcher, "transport.record").at ("recording");
    CHECK (started.at ("startBeat") == 4.0);
    // During the count-in the playhead runs before the start (one bar = 4 beats before it), still recording.
    CHECK (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() < 3.5; }, 2.0));
    CHECK (rig.transport().at ("recording").at ("active") == true);
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 6.0; }));
    call (rig.dispatcher, "transport.stop");

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    CHECK (std::abs (clips[0].at ("start").get<double>() - 4.0) * secondsPerBeat <= 0.001);
    CHECK (clips[0].at ("length").get<double>() >= 1.9);
}

namespace
{
/** T-194: where Tracktion ended the recording (the block in which the stop took effect), as Tracktion reports it to its
    listeners. `finishDelayMs` makes finishing the take slow (as a slow disk or many tracks do), after that moment. */
class TakeEndProbe final : private tracktion::TransportControl::Listener
{
public:
    explicit TakeEndProbe (RecordingRig& rig, int finishDelayMs = 0)
        : edit (rig.dispatcher.context().project()->edit())
        , delayMs (finishDelayMs)
        , blockBeats (rig.device().getCurrentBufferSizeSamples() / sampleRate / secondsPerBeat)
    {
        edit.getTransport().addListener (this);
    }
    ~TakeEndProbe() override { edit.getTransport().removeListener (this); }
    TakeEndProbe (const TakeEndProbe&) = delete;
    TakeEndProbe& operator= (const TakeEndProbe&) = delete;

    /** The playhead and the clip end after transport.pause, against that block. */
    void check (double endedAt, const json& clip, bool audio) const
    {
        REQUIRE (endBeat.has_value());
        const auto clipEnd = clip.at ("start").get<double>() + clip.at ("length").get<double>();
        INFO ("recording ended at " << *endBeat << ", playhead " << endedAt << ", clip " << clip.dump());
        CHECK (endedAt == Catch::Approx (*endBeat).margin (1.0e-6));
        CHECK (clipEnd <= endedAt + 1.0e-6);
        // Tracktion records a block before it plays it, one block earlier on the timeline: the last block may be
        // missing from the file (ADR-105). A MIDI clip has no file and ends exactly there.
        CHECK (clipEnd >= endedAt - (audio ? blockBeats : 0.0) - 1.0e-6);
    }

    [[nodiscard]] int finishedTakes() const { return finished; }

private:
    void recordingStopped (tracktion::SyncPoint syncPoint, bool) override
    {
        if (!endBeat) // Tracktion calls this again when it has finished the take
            endBeat = edit.tempoSequence.toBeats (syncPoint.unloopedTime).inBeats();
    }
    void recordingFinished (tracktion::InputDeviceInstance&, tracktion::EditItemID,
                            const juce::ReferenceCountedArray<tracktion::Clip>&) override
    {
        ++finished;
        if (delayMs > 0)
            std::this_thread::sleep_for (std::chrono::milliseconds (delayMs));
    }

    tracktion::Edit& edit;
    const int delayMs;
    const double blockBeats;
    int finished = 0;
    std::optional<double> endBeat;
};
} // namespace

TEST_CASE ("T-194 AC1 after a take the playhead is where recording ended, however long finishing the take took",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    const auto midi = call (rig.dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id");
    call (rig.dispatcher, "track.setInput",
          {{"trackId", midi}, {"midiInput", vibe::audio::testMidiInputDeviceId().toStdString()}});
    call (rig.dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});

    call (rig.dispatcher, "transport.setPosition", {{"position", 4.0}});
    call (rig.dispatcher, "transport.record");
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 6.0; }));
    const TakeEndProbe probe (rig, 150);
    const auto endedAt = call (rig.dispatcher, "transport.pause").at ("position").get<double>();
    REQUIRE (probe.finishedTakes() >= 1);

    const auto audioClips = rig.clipsOf (audio);
    const auto midiClips = rig.clipsOf (midi); // no notes: an empty clip as long as the take
    REQUIRE (audioClips.size() == 1);
    REQUIRE (midiClips.size() == 1);
    probe.check (endedAt, audioClips[0], true);
    probe.check (endedAt, midiClips[0], false);
    vibe::test::pumpMessageLoop (400); // Tracktion's transport timer copies the play head's position
    CHECK (rig.transport().at ("position") == endedAt);
}

TEST_CASE (
    "T-189 AC3 Stop and Pause during a recording with count-in keep the full take; Stop returns to the take start",
    "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "transport.setMetronome", {{"countInBars", 1}});
    const auto position = [&] { return rig.transport().at ("position").get<double>(); };

    // An earlier playback from another beat: its start must not be used.
    call (rig.dispatcher, "transport.setPosition", {{"position", 1.0}});
    call (rig.dispatcher, "transport.play");
    vibe::test::pumpMessageLoop (100);
    call (rig.dispatcher, "transport.stop");

    const auto* const command = GENERATE ("transport.stop", "transport.pause");
    INFO (command);
    const bool stop = std::string_view (command) == "transport.stop";
    call (rig.dispatcher, "transport.setPosition", {{"position", 4.0}});

    SECTION ("during the take")
    {
        call (rig.dispatcher, "transport.record");
        double reached = 0.0;
        REQUIRE (waitFor (
            [&]
            {
                reached = rig.transport().at ("recording").at ("currentBeat").get<double>();
                return reached >= 6.0;
            }));
        const TakeEndProbe probe (rig);
        const auto ended = call (rig.dispatcher, command);
        CHECK (ended.at ("playing") == false);
        CHECK (ended.at ("recording").at ("active") == false);

        const auto clips = rig.clipsOf (track);
        REQUIRE (clips.size() == 1);
        const auto clipStart = clips[0].at ("start").get<double>();
        const auto clipEnd = clipStart + clips[0].at ("length").get<double>();
        INFO ("clip " << clipStart << " to " << clipEnd << ", reached " << reached);
        CHECK (std::abs (clipStart - 4.0) * secondsPerBeat <= 0.001);
        // The whole take (less the input latency of a block or two, ADR-105).
        CHECK ((reached - clipEnd) * secondsPerBeat <= 0.02);

        const auto endedAt = ended.at ("position").get<double>();
        if (stop)
            CHECK (endedAt == Catch::Approx (4.0).margin (1.0e-6));
        else
            probe.check (endedAt, clips[0], true); // T-194: exactly where recording ended
        vibe::test::pumpMessageLoop (400);
        CHECK (position() == Catch::Approx (endedAt).margin (1.0e-6));
        CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");
        CHECK (call (rig.dispatcher, "transport.stop").at ("position") == 0.0);
        CHECK (rig.clipsOf (track) == clips);
    }

    SECTION ("before Tracktion started the take")
    {
        call (rig.dispatcher, "transport.record");
        CHECK (call (rig.dispatcher, command).at ("position").get<double>() == Catch::Approx (4.0).margin (1.0e-6));
        CHECK (rig.clipsOf (track).empty());
    }

    SECTION ("during the count-in")
    {
        call (rig.dispatcher, "transport.record");
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() < 3.0; }));
        const auto endedAt = call (rig.dispatcher, command).at ("position").get<double>();
        if (stop)
            CHECK (endedAt == Catch::Approx (4.0).margin (1.0e-6));
        else
            CHECK (endedAt < 3.5);
    }
}

TEST_CASE ("T-189 a recording started while playing does not change where Stop returns to",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "transport.setPosition", {{"position", 2.0}});
    call (rig.dispatcher, "transport.play");
    REQUIRE (waitFor ([&] { return rig.transport().at ("position").get<double>() >= 3.0; }));
    call (rig.dispatcher, "transport.record");
    REQUIRE (waitFor ([&] { return rig.transport().at ("position").get<double>() >= 5.0; }));
    CHECK (call (rig.dispatcher, "transport.stop").at ("position").get<double>() ==
           Catch::Approx (2.0).margin (1.0e-6));
    CHECK (rig.clipsOf (track).size() == 1);
}

TEST_CASE ("T-073 a take replaces existing clips in its range and undo brings them back",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    // A 4 s clip at beat 0 (0..8 beats) on the recorded track.
    const auto existingFile = rig.files.file ("existing.wav");
    REQUIRE (vibe::test::writeSineWav (existingFile, 4.0));
    call (rig.dispatcher, "clip.importAudio",
          {{"trackId", track}, {"filePath", pathOf (existingFile)}, {"start", 0.0}});
    const auto before = rig.clipsOf (track);
    REQUIRE (before.size() == 1);

    rig.recordFor (2.0, 2.0); // from beat 2 to about beat 4
    const auto after = rig.clipsOf (track);
    INFO (json (after).dump());
    REQUIRE (after.size() == 3); // split: 0..2, the take, the rest
    const auto takeIt = std::find_if (after.begin(), after.end(),
                                      [&] (const json& c) { return c.at ("audioFile") != before[0].at ("audioFile"); });
    REQUIRE (takeIt != after.end());
    const auto takeEnd = takeIt->at ("start").get<double>() + takeIt->at ("length").get<double>();
    for (const auto& clip : after)
    {
        if (&clip == &*takeIt)
            continue;
        const auto start = clip.at ("start").get<double>();
        const auto end = start + clip.at ("length").get<double>();
        CHECK ((end <= 2.0 + 1e-6 || start >= takeEnd - 1e-6)); // nothing overlaps the take
    }

    call (rig.dispatcher, "edit.undo");
    CHECK (rig.clipsOf (track) == before);
}

TEST_CASE ("T-136 a source that is being recorded triggers with what its track plays",
           "[recording][sidechain][realtime][testdevices]")
{
    // The clips of a track keep playing under a take, and a sidechain hears them too, also from a muted source.
    const auto midi = GENERATE (false, true);
    const auto muted = GENERATE (false, true);
    INFO ((midi ? "MIDI take" : "audio take") << (muted ? ", muted source" : ""));
    RecordingRig rig;
    const auto file = rig.files.file ("tone.wav");
    REQUIRE (vibe::test::writeSineWav (file, 30.0));
    std::string source;
    if (midi)
    {
        source = call (rig.dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        call (rig.dispatcher, "device.addInstrument", {{"trackId", source}});
        const auto clip =
            call (rig.dispatcher, "clip.createMidi", {{"trackId", source}, {"start", 0.0}, {"length", 60.0}})
                .at ("clip")
                .at ("id");
        json notes = json::array();
        for (int beat = 0; beat < 60; ++beat)
            for (const auto pitch : {48, 55, 60})
                notes.push_back ({{"pitch", pitch}, {"start", beat}, {"length", 0.9}, {"velocity", 127}});
        call (rig.dispatcher, "notes.add", {{"clipId", clip}, {"notes", notes}});
        call (rig.dispatcher, "track.setInput",
              {{"trackId", source}, {"midiInput", vibe::audio::testMidiInputDeviceId().toStdString()}});
        call (rig.dispatcher, "track.setArmed", {{"trackId", source}, {"armed", true}});
    }
    else
    {
        source = rig.armedTrack (json::array ({"Test In 1"}));
        call (rig.dispatcher, "clip.importAudio", {{"trackId", source}, {"filePath", pathOf (file)}, {"start", 0.0}});
    }
    call (rig.dispatcher, "track.setMute", {{"trackId", source}, {"muted", muted}});

    const auto pad = call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (rig.dispatcher, "clip.importAudio", {{"trackId", pad}, {"filePath", pathOf (file)}, {"start", 0.0}});
    const auto device = call (rig.dispatcher, "device.addEffect", {{"trackId", pad}, {"pluginId", "compressor"}})
                            .at ("device")
                            .at ("id");
    call (rig.dispatcher, "device.setParameter",
          {{"deviceId", device}, {"parameterId", "threshold"}, {"value", -50.0}});
    call (rig.dispatcher, "device.setSidechain", {{"deviceId", device}, {"sourceTrackId", source}});
    const auto reduction = [&]
    { return call (rig.dispatcher, "live.getData", {{"deviceId", device}}).at ("gainReductionDb").get<double>(); };

    call (rig.dispatcher, "transport.play");
    CHECK (waitFor ([&] { return reduction() > 6.0; }));
    call (rig.dispatcher, "transport.stop");
    CHECK (waitFor ([&] { return reduction() < 0.5; }));

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    call (rig.dispatcher, "transport.record");
    REQUIRE (waitFor (
        [&]
        {
            const auto recording = call (rig.dispatcher, "transport.get").at ("recording");
            return recording.at ("active") == true && recording.at ("currentBeat").get<double>() > 1.0;
        }));
    CHECK (waitFor ([&] { return reduction() > 6.0; }));
    const auto meters = call (rig.dispatcher, "mixer.getMeters").at ("tracks");
    const auto meter = std::find_if (meters.begin(), meters.end(),
                                     [&source] (const json& entry) { return entry.at ("trackId") == source; });
    REQUIRE (meter != meters.end());
    CHECK ((meter->at ("peakDb").get<double>() > -20.0) == !muted);
    call (rig.dispatcher, "transport.stop");
}

TEST_CASE ("T-073 transport.record refuses without an armed input and with the loop on",
           "[recording][commands][testdevices]")
{
    RecordingRig rig;
    const auto track =
        call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    auto data = callExpectingError (rig.dispatcher, "transport.record", json::object(), ErrorCode::notSupported);
    CHECK (data.at ("reason") == "nothing_armed");

    // An input without arm is not enough either.
    call (rig.dispatcher, "track.setInput", {{"trackId", track}, {"audioChannels", {"Test In 1"}}});
    data = callExpectingError (rig.dispatcher, "transport.record", json::object(), ErrorCode::notSupported);
    CHECK (data.at ("reason") == "nothing_armed");

    call (rig.dispatcher, "track.setArmed", {{"trackId", track}, {"armed", true}});
    call (rig.dispatcher, "transport.setLoop", {{"enabled", true}});
    data = callExpectingError (rig.dispatcher, "transport.record", json::object(), ErrorCode::notSupported);
    CHECK (data.at ("reason") == "loop");
    const auto state = rig.transport();
    CHECK (state.at ("playing") == false);
    CHECK (state.at ("recording").at ("active") == false);
}

TEST_CASE ("T-073 transport.record without a project fails with no_project", "[recording][commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    callExpectingError (dispatcher, "transport.record", json::object(), ErrorCode::noProject);
}

TEST_CASE ("T-073 commands that would end a recording finish the take first as its own undo step",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));

    SECTION ("transport.setPosition")
    {
        call (rig.dispatcher, "transport.record");
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 1.0; }));
        const auto moved = call (rig.dispatcher, "transport.setPosition", {{"position", 16.0}});
        CHECK (moved.at ("recording").at ("active") == false);
        CHECK (moved.at ("position") == 16.0);
        CHECK (rig.clipsOf (track).size() == 1);
        CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");
    }

    SECTION ("transport.setTempo (undoable: the take and the tempo change are two steps)")
    {
        call (rig.dispatcher, "transport.record");
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 1.0; }));
        call (rig.dispatcher, "transport.setTempo", {{"tempoBpm", 100.0}});
        CHECK (rig.transport().at ("recording").at ("active") == false);
        CHECK (rig.clipsOf (track).size() == 1);
        CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.setTempo");
        CHECK (rig.clipsOf (track).size() == 1);
        CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
        CHECK (rig.clipsOf (track).empty());
    }

    SECTION ("project.render does not end the take (T-213)")
    {
        call (rig.dispatcher, "transport.record");
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 1.0; }));
        call (rig.dispatcher, "project.render",
              {{"path", pathOf (rig.files.file ("render.wav"))}, {"start", 0.0}, {"end", 1.0}});
        CHECK (rig.transport().at ("recording").at ("active") == true);
        CHECK (rig.clipsOf (track).empty());
        call (rig.dispatcher, "transport.stop");
        CHECK (rig.clipsOf (track).size() == 1);
        CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");
    }

    SECTION ("other commands keep recording (mixer, other tracks, save)")
    {
        call (rig.dispatcher, "transport.record");
        call (rig.dispatcher, "mixer.setVolume", {{"trackId", track}, {"volumeDb", -3.0}});
        call (rig.dispatcher, "track.create", {{"kind", "audio"}});
        call (rig.dispatcher, "project.save", {{"path", pathOf (rig.files.file ("Live.vibe"))}});
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 1.0; }));
        call (rig.dispatcher, "track.create", {{"kind", "midi"}});
        call (rig.dispatcher, "mixer.setPan", {{"trackId", track}, {"pan", 0.5}});
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 2.0; }));
        CHECK (rig.transport().at ("recording").at ("active") == true);
        call (rig.dispatcher, "transport.stop");
        // Recorded into the staging folder, stored into the project folder saved meanwhile.
        const auto clips = rig.clipsOf (track);
        REQUIRE (clips.size() == 1);
        CHECK (rig.files.file ("Live.vibe").getChildFile (clips[0].at ("audioFile").get<std::string>()).existsAsFile());
    }
}

TEST_CASE ("T-073 ADR-104 a take survives the graph rebuilds caused by another track's input, arm and monitor changes",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto recordedTrack = rig.armedTrack (json::array ({"Test In 1"}));
    const auto other =
        call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    call (rig.dispatcher, "transport.record");
    const std::vector<std::pair<std::string, json>> changes{
        {"track.setInput", {{"trackId", other}, {"audioChannels", {"Test In 2"}}}},
        {"track.setMonitor", {{"trackId", other}, {"monitor", "in"}}},
        {"track.setArmed", {{"trackId", other}, {"armed", true}}},
        {"track.setInput", {{"trackId", other}, {"audioChannels", {"Test In 1", "Test In 2"}}}},
        {"track.setArmed", {{"trackId", other}, {"armed", false}}},
        {"track.setInput", {{"trackId", other}}},
    };
    double beat = 0.5;
    for (const auto& [method, params] : changes)
    {
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= beat; }));
        call (rig.dispatcher, method, params);
        const auto recording = rig.transport().at ("recording");
        CHECK (recording.at ("active") == true);
        CHECK (recording.at ("trackIds").front() == recordedTrack);
        beat += 0.5;
    }
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 5.0; }));
    call (rig.dispatcher, "transport.stop");

    const auto clips = rig.clipsOf (recordedTrack);
    REQUIRE (clips.size() == 1);
    CHECK (clips[0].at ("length").get<double>() >= 4.9);
    // Armed during the take: punched in from there until it was disarmed or the take stopped (Tracktion, like Ableton).
    const auto punched = rig.clipsOf (other);
    REQUIRE (punched.size() == 1);
    CHECK (punched[0].at ("start").get<double>() >= 1.5);
    // No gap or jump: the whole take is one contiguous stretch of the source.
    checkContiguousTake (readAll (rig.audioFileOf (clips[0])), rig.source, 0, rig.deviceReport());
}

namespace
{
/** T-112: an extra audio callback that, in the next block after stall(), busy-waits for the given time. It runs after
    Tracktion's callback inside juce::AudioDeviceManager's CPU load measurement, so the block looks like one the OS
    preempted for that long (a loaded CI machine; headless audio threads are not real-time, ADR-113). Test only: the
    audio thread waits here on purpose. */
class BlockStaller final : public juce::AudioIODeviceCallback
{
public:
    void stall (double milliseconds) noexcept { pendingMs.store (milliseconds); }
    [[nodiscard]] int stalls() const noexcept { return done.load(); }

    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const* outputChannelData,
                                           int numOutputChannels, int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override
    {
        // JUCE adds the scratch output of every callback after the first into the device output: write silence.
        for (int channel = 0; channel < numOutputChannels; ++channel)
            if (outputChannelData != nullptr && outputChannelData[channel] != nullptr)
                juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);

        const auto milliseconds = pendingMs.exchange (0.0);
        if (milliseconds <= 0.0)
            return;
        const auto until = juce::Time::getMillisecondCounterHiRes() + milliseconds;
        while (juce::Time::getMillisecondCounterHiRes() < until)
        {
        }
        done.fetch_add (1);
    }

    void audioDeviceAboutToStart (juce::AudioIODevice*) override {}
    void audioDeviceStopped() override {}

private:
    std::atomic<double> pendingMs{0.0};
    std::atomic<int> done{0};
};

struct ScopedAudioCallback
{
    ScopedAudioCallback (juce::AudioDeviceManager& m, juce::AudioIODeviceCallback& c)
        : manager (m)
        , callback (c)
    {
        manager.addAudioCallback (&callback);
    }
    ~ScopedAudioCallback() { manager.removeAudioCallback (&callback); }
    ScopedAudioCallback (const ScopedAudioCallback&) = delete;
    ScopedAudioCallback& operator= (const ScopedAudioCallback&) = delete;

    juce::AudioDeviceManager& manager;
    juce::AudioIODeviceCallback& callback;
};
} // namespace

TEST_CASE ("T-112 a take stays one contiguous stretch of the input when audio blocks overrun (CPU load spikes)",
           "[recording][realtime][testdevices]")
{
    // Tracktion skips whole blocks (no input recorded, its stream time stands still) while JUCE's measured CPU load
    // is above its mute limit (DeviceManager::setCpuLimitBeforeMuting, 0.98); one block taking several periods
    // puts the load there for several blocks. Headless engines must record every block (EngineHost, T-112).
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    BlockStaller staller;
    const ScopedAudioCallback registered (rig.host.engine().getDeviceManager().deviceManager, staller);

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    call (rig.dispatcher, "transport.record");
    int stalls = 0;
    for (const double beat : {0.5, 1.0, 1.5})
    {
        REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= beat; }));
        staller.stall (40.0); // 7.5 periods of 256 samples at 48 kHz
        ++stalls;
        REQUIRE (waitFor ([&] { return staller.stalls() == stalls; }));
    }
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 2.5; }));
    call (rig.dispatcher, "transport.stop");

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    CHECK (clips[0].at ("length").get<double>() >= 2.4);
    checkContiguousTake (readAll (rig.audioFileOf (clips[0])), rig.source, 0, rig.deviceReport());
}

TEST_CASE ("T-110 a track armed during the take on another input records with Vibe's settings into the project",
           "[recording][realtime][testdevices]")
{
    // Tracktion punches a track armed during the take in on its own. Its input device ("Test In 2" here) was not
    // armed when the take started; it must still record like the others (32-bit float WAV in the project's audio
    // folder), not with Tracktion's defaults (24-bit, "<working folder>/_<track>_Take_<n>.wav").
    RecordingRig rig;
    rig.armedTrack (json::array ({"Test In 1"}));
    const auto other =
        call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    call (rig.dispatcher, "track.setInput", {{"trackId", other}, {"audioChannels", {"Test In 2"}}});
    call (rig.dispatcher, "track.setMonitor", {{"trackId", other}, {"monitor", "off"}});

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("active") == true);
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 1.0; }));
    call (rig.dispatcher, "track.setArmed", {{"trackId", other}, {"armed", true}});
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 4.0; }));
    const auto recording = rig.transport().at ("recording");
    CHECK (std::find (recording.at ("trackIds").begin(), recording.at ("trackIds").end(), other) !=
           recording.at ("trackIds").end());
    call (rig.dispatcher, "transport.stop");

    const auto punched = rig.clipsOf (other);
    REQUIRE (punched.size() == 1);
    const auto file = rig.audioFileOf (punched[0]);
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    CHECK (reader->bitsPerSample == 32);
    CHECK (reader->usesFloatingPointData);
    // Nothing of the take outside the project: no temporary recording file is left in the audio folder either.
    const auto leftovers = file.getParentDirectory().findChildFiles (
        juce::File::findFiles, false, juce::String (vibe::model::recordingFilePrefix) + "*");
    CHECK (leftovers.isEmpty());
}

TEST_CASE ("T-073 commandEndsRecording lists only schema commands", "[recording][commands]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    for (const auto* name :
         {"audio.setDevice", "edit.redo", "edit.undo", "midi.setInputController", "midi.setInputEnabled",
          "plugins.scan", "project.new", "project.open", "recovery.restore", "transport.pause", "transport.setLoop",
          "transport.setPosition", "transport.setTempo", "transport.setTimeSignature", "transport.stop",
          "version.setAB", "version.switch", "version.toggleAB"})
        CHECK (dispatcher.hasHandler (name));
}

namespace
{
/** Starts recording and waits until the take has `beats` beats. */
void recordAtLeast (RecordingRig& rig, double beats)
{
    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("active") == true);
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= beats; }));
}

bool hasTrack (RecordingRig& rig, const std::string& trackId)
{
    const auto snapshot = rig.project();
    return std::any_of (snapshot.at ("tracks").begin(), snapshot.at ("tracks").end(),
                        [&] (const json& track) { return track.at ("id") == trackId; });
}
} // namespace

TEST_CASE ("T-073 review 1 track.delete of a recorded track finishes the take; undo brings the track back with it",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    const auto other =
        call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    recordAtLeast (rig, 1.0);

    // Another track: the recording goes on.
    call (rig.dispatcher, "track.delete", {{"trackId", other}});
    CHECK (rig.transport().at ("recording").at ("active") == true);

    // The recorded track: the take is finished first (its own step), then the track goes.
    call (rig.dispatcher, "track.delete", {{"trackId", track}});
    CHECK (rig.transport().at ("recording").at ("active") == false);
    CHECK_FALSE (hasTrack (rig, track));
    call (rig.dispatcher, "transport.stop");

    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "track.delete");
    REQUIRE (hasTrack (rig, track));
    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    CHECK (clips[0].at ("length").get<double>() >= 1.0);
    CHECK (rig.audioFileOf (clips[0]).existsAsFile());
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).empty());
}

TEST_CASE ("T-073 review 6 edit.batch ends the take only if one of its commands would",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    const auto other =
        call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    recordAtLeast (rig, 0.5);

    call (rig.dispatcher, "edit.batch",
          {{"commands", json::array ({{{"method", "track.rename"}, {"params", {{"trackId", other}, {"name", "B"}}}},
                                      {{"method", "track.delete"}, {"params", {{"trackId", other}}}}})}});
    CHECK (rig.transport().at ("recording").at ("active") == true);
    CHECK (rig.clipsOf (track).empty());

    SECTION ("a batch with transport.setTempo")
    {
        call (rig.dispatcher, "edit.batch",
              {{"commands", json::array ({{{"method", "transport.setTempo"}, {"params", {{"tempoBpm", 100.0}}}}})}});
    }
    SECTION ("a batch deleting the recorded track")
    {
        call (rig.dispatcher, "edit.batch",
              {{"commands", json::array ({{{"method", "track.delete"}, {"params", {{"trackId", track}}}}})}});
    }
    CHECK (rig.transport().at ("recording").at ("active") == false);
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "edit.batch");
    REQUIRE (rig.clipsOf (track).size() == 1);
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");
}

TEST_CASE ("T-212 AC3 a batch that deletes the recorded track by reference finishes the take first",
           "[recording][realtime][testdevices][references]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    recordAtLeast (rig, 0.5);
    const auto ref = [] (const char* path) { return json{{"$result", 0}, {"path", path}}; };
    const auto command = [] (const char* method, const json& params)
    { return json{{"method", method}, {"params", params}}; };

    // References that delete nothing do not end the take.
    call (rig.dispatcher, "edit.batch",
          {{"commands",
            json::array ({command ("track.rename", {{"trackId", track}, {"name", "A"}}),
                          command ("track.setColor", {{"trackId", ref ("track.id")}, {"color", "#3FA9F5"}})})}});
    REQUIRE (rig.transport().at ("recording").at ("active") == true);

    json commands;
    SECTION ("the track itself")
    {
        commands = {command ("track.rename", {{"trackId", track}, {"name", "B"}}),
                    command ("track.delete", {{"trackId", ref ("track.id")}})};
    }
    SECTION ("a new group around it")
    {
        commands = {command ("track.group", {{"trackIds", {track}}}),
                    command ("track.delete", {{"trackId", ref ("group.id")}})};
    }
    call (rig.dispatcher, "edit.batch", {{"commands", commands}});
    CHECK (rig.transport().at ("recording").at ("active") == false);
    CHECK_FALSE (hasTrack (rig, track));

    // The take is a step of its own and is there again.
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "edit.batch");
    REQUIRE (hasTrack (rig, track));
    REQUIRE (rig.clipsOf (track).size() == 1);
    CHECK (rig.audioFileOf (rig.clipsOf (track)[0]).existsAsFile());
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");
}

TEST_CASE ("T-073 review 6 edit.undo during a recording removes the take; edit.redo brings it back",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "mixer.setVolume", {{"trackId", track}, {"volumeDb", -3.0}});
    recordAtLeast (rig, 1.0);

    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.transport().at ("recording").at ("active") == false);
    CHECK (rig.clipsOf (track).empty());
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "mixer.setVolume");
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).size() == 1);
}

TEST_CASE ("T-073 review 6 edit.redo during a recording finishes the take, which clears the redo history",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "mixer.setVolume", {{"trackId", track}, {"volumeDb", -3.0}});
    call (rig.dispatcher, "edit.undo");
    REQUIRE (call (rig.dispatcher, "edit.getHistory").at ("redoDescription") == "mixer.setVolume");
    recordAtLeast (rig, 1.0);

    const auto redone = rig.dispatcher.dispatch ("edit.redo", json::object());
    INFO (redone.toJson().dump());
    CHECK (rig.transport().at ("recording").at ("active") == false);
    REQUIRE (rig.clipsOf (track).size() == 1);
    const auto history = call (rig.dispatcher, "edit.getHistory");
    CHECK (history.at ("undoDescription") == "transport.record");
    CHECK_FALSE (history.contains ("redoDescription"));
    REQUIRE (redone.ok());
    CHECK (redone.value().at ("applied") == false);
}

TEST_CASE ("T-073 review 3 a take Tracktion ends on its own is one undo step of its own and is announced",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "mixer.setVolume", {{"trackId", track}, {"volumeDb", -3.0}});
    recordAtLeast (rig, 1.0);
    CHECK (rig.dispatcher.takeEngineChanges().empty());

    // What a device-list rebuild (hotplug) does: Tracktion stops every recording transport (stopIfRecording).
    const auto handles = tracktion::TransportControl::restartAllTransports (rig.host.engine(), false);
    vibe::test::pumpMessageLoop (50);

    const auto changes = rig.dispatcher.takeEngineChanges();
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].cause == "transport.record");
    REQUIRE (changes[0].reason.has_value());
    CHECK (changes[0].reason->code == vibe::schema::ProjectChangeReasonCode::recordingStopped); // T-110
    CHECK (rig.dispatcher.takeEngineChanges().empty());
    CHECK (rig.transport().at ("recording").at ("active") == false);
    REQUIRE (rig.clipsOf (track).size() == 1);
    CHECK (rig.audioFileOf (rig.clipsOf (track)[0]).existsAsFile());
    CHECK (call (rig.dispatcher, "project.get").at ("dirty") == true);

    // Its own step: undoing it removes only the take, the volume change before it stays.
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).empty());
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "mixer.setVolume");
}

namespace
{
/** Makes the deferred start of `rig`'s next recording fail (T-110): right before Tracktion's record() runs, Tracktion's
    inputs are disarmed behind the command layer's back, so Tracktion refuses to record (nothing armed). Done from the
    Recorder's hook, not after transport.record returns: updates the message loop runs before the deferred start can
    put the arm flags back first (TrackInputSync after a device change: Windows CI, T-110 attempt 2), and the take then
    starts. Returns how often the hook ran and how many targets it disarmed. */
struct FailingDeferredStart
{
    int runs = 0;
    int disarmed = 0;
};

std::shared_ptr<FailingDeferredStart> failDeferredStart (RecordingRig& rig)
{
    auto result = std::make_shared<FailingDeferredStart>();
    auto& project = *rig.dispatcher.context().project();
    project.recorder().setBeforeDeferredRecordForTesting (
        [result, &project]
        {
            ++result->runs;
            for (auto* input : project.edit().getAllInputDevices())
                for (const auto target : input->getTargets())
                    if (input->isRecordingEnabled (target))
                    {
                        input->setRecordingEnabled (target, false);
                        ++result->disarmed;
                    }
        });
    return result;
}
} // namespace

TEST_CASE ("T-073 review 7 a recording whose deferred start fails ends with active false and is announced",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    // What made the old version of this test start the take on Windows CI: a device change queued ahead of the
    // deferred start makes TrackInputSync apply the tracks' arm flags again before it.
    rig.host.engine().getDeviceManager().sendChangeMessage();
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    const auto failing = failDeferredStart (rig);
    REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("active") == true);
    CHECK (failing->runs == 0); // deferred: from the message loop, after the command returned

    // Until the deferred start has run (its state, not a time: a loaded machine can take longer than 100 ms).
    CHECK (waitFor ([&] { return rig.transport().at ("recording").at ("active") == false; }));
    CHECK (failing->runs == 1);
    CHECK (failing->disarmed == 1);
    const auto changes = rig.dispatcher.takeEngineChanges();
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].cause == "transport.record");
    REQUIRE (changes[0].reason.has_value());
    CHECK (changes[0].reason->code == vibe::schema::ProjectChangeReasonCode::recordStartFailed); // T-110
    CHECK (rig.clipsOf (track).empty());
}

TEST_CASE ("T-110 re-review R1 a deferred start that fails after a count-in placement keeps the playhead",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "transport.setMetronome", {{"countInBars", 1}});
    call (rig.dispatcher, "transport.setPosition", {{"position", 8.0}});
    const auto failing = failDeferredStart (rig);
    REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("active") == true);
    CHECK (failing->runs == 0);

    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("active") == false; }));
    CHECK (failing->runs == 1);
    CHECK (failing->disarmed == 1);
    // The play head was put at the count-in start (beat 3.5) before Tracktion refused: it is back at beat 8 at once,
    // and Tracktion's transport timer (which copies a stopped play head into the position) keeps beat 8.
    auto& edit = rig.dispatcher.context().project()->edit();
    auto* context = edit.getTransport().getCurrentPlaybackContext();
    REQUIRE (context != nullptr);
    const auto beat8 = edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (8.0));
    CHECK (std::abs ((context->getPosition() - beat8).inSeconds()) <= 1.0 / sampleRate);
    vibe::test::pumpMessageLoop (300);
    CHECK (std::abs (rig.transport().at ("position").get<double>() - 8.0) < 1e-6);
    CHECK (std::abs ((context->getPosition() - beat8).inSeconds()) <= 1.0 / sampleRate);
    const auto changes = rig.dispatcher.takeEngineChanges();
    REQUIRE (changes.size() == 1);
    REQUIRE (changes[0].reason.has_value());
    CHECK (changes[0].reason->code == vibe::schema::ProjectChangeReasonCode::recordStartFailed);
    CHECK (rig.clipsOf (track).empty());
}

TEST_CASE ("T-110 re-review R2 the record play-head start snaps to 0 before the count-in, as Tracktion does",
           "[recording]")
{
    RecordingRig rig;
    auto& edit = rig.dispatcher.context().project()->edit();
    const auto nearZero = tracktion::TimePosition::fromSeconds (0.004);
    // No count-in: the snap alone.
    CHECK (vibe::model::recordPlayHeadStart (edit, nearZero) == tracktion::TimePosition());
    CHECK (vibe::model::recordPlayHeadStart (edit, tracktion::TimePosition::fromSeconds (0.006)) ==
           tracktion::TimePosition::fromSeconds (0.006));

    call (rig.dispatcher, "transport.setMetronome", {{"countInBars", 1}});
    const vibe::model::ScopedCountIn countIn (edit);
    REQUIRE (edit.getNumCountInBeats() == 4);
    // 4 + 0.5 beats before 0 (not before 4 ms): 120 BPM, 0.5 s per beat.
    CHECK (std::abs (vibe::model::recordPlayHeadStart (edit, nearZero).inSeconds() - (-4.5 * secondsPerBeat)) < 1e-9);
    CHECK (std::abs (vibe::model::recordPlayHeadStart (edit, tracktion::TimePosition::fromSeconds (4.0)).inSeconds() -
                     (4.0 - 4.5 * secondsPerBeat)) < 1e-9);
}

TEST_CASE ("T-073 re-review R1 a recording Tracktion stops without a take of ours announces no change",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    rig.armedTrack (json::array ({"Test In 1"}));
    CHECK (rig.dispatcher.takeEngineChanges().empty());

    // Tracktion records and stops behind the command layer's back (discarding the recording, so it inserts no
    // clip): its recordingStopped() calls (performStop() makes two) reach the recorder while no take is active.
    auto& project = *rig.dispatcher.context().project();
    auto& transport = project.edit().getTransport();
    // Tracktion records with its own device settings here (no Recorder): keep its file out of the working folder
    // (Tracktion's default mask names it "<working folder>/_<track>_Take_<n>.wav").
    auto& devices = rig.host.engine().getDeviceManager();
    for (int i = 0; i < devices.getNumWaveInDevices(); ++i)
        devices.getWaveInDevice (i)->setFilenameMask (rig.files.file ("tracktion-only").getFullPathName());
    transport.record (false);
    vibe::test::pumpMessageLoop (50);
    REQUIRE (transport.isRecording());
    CHECK_FALSE (project.recorder().isActive());
    transport.stop (true, false);
    vibe::test::pumpMessageLoop (50);

    REQUIRE_FALSE (transport.isRecording());
    CHECK (rig.dispatcher.takeEngineChanges().empty());
}

namespace
{
json volumePoints (RecordingRig& rig, const std::string& trackId)
{
    return call (rig.dispatcher, "automation.get", {{"trackId", trackId}, {"target", "volume"}})
        .at ("lane")
        .at ("points");
}

std::vector<double> beatsOf (const json& points)
{
    std::vector<double> beats;
    for (const auto& point : points)
        beats.push_back (point.at ("beat").get<double>());
    return beats;
}

json breakpoint (double beat, double value)
{
    return json{{"beat", beat}, {"value", value}, {"curve", 0}};
}
} // namespace

TEST_CASE ("T-102 T-073 edit.undo during a recording with an open breakpoint gesture finishes the take, splits the "
           "gesture and undoes the gesture's change so far",
           "[recording][realtime][testdevices][gestures][automation][undo]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "automation.setPoints",
          {{"trackId", track},
           {"target", "volume"},
           {"points", json::array ({breakpoint (0, -20), breakpoint (8, -6)})}});
    vibe::test::pumpMessageLoop (5);
    recordAtLeast (rig, 1.0);

    auto& gestures = rig.dispatcher.context().gestures();
    const auto gestureCall = [&] (const std::string& phase, double beat, double value)
    {
        call (rig.dispatcher, "automation.setPoints",
              {{"trackId", track},
               {"target", "volume"},
               {"points", json::array ({breakpoint (beat, value)})},
               {"start", 2},
               {"end", beat},
               {"gesture", {{"id", "drag"}, {"phase", phase}}}});
        vibe::test::pumpMessageLoop (5);
    };
    gestureCall ("begin", 2, -30);
    CHECK (beatsOf (volumePoints (rig, track)) == std::vector<double>{0, 2, 8});
    CHECK (rig.transport().at ("recording").at ("active") == true);

    // Order: the take becomes its own step, then the gesture's change so far, then edit.undo undoes the latter.
    const auto undone = call (rig.dispatcher, "edit.undo");
    vibe::test::pumpMessageLoop (5);
    CHECK (undone.at ("applied") == true);
    CHECK (undone.value ("description", std::string()) == "automation.setPoints");
    CHECK (rig.transport().at ("recording").at ("active") == false);
    REQUIRE (rig.clipsOf (track).size() == 1); // the take survives the undo
    CHECK (beatsOf (volumePoints (rig, track)) == std::vector<double> ({0, 8}));
    CHECK (gestures.size() == 1);
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");

    // The gesture goes on from the restored lane and ends as one more step.
    gestureCall ("end", 3, -40);
    CHECK (gestures.size() == 0);
    CHECK (beatsOf (volumePoints (rig, track)) == std::vector<double> ({0, 3, 8}));

    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "automation.setPoints");
    CHECK (beatsOf (volumePoints (rig, track)) == std::vector<double> ({0, 8}));
    REQUIRE (rig.clipsOf (track).size() == 1);
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).empty());
    CHECK (beatsOf (volumePoints (rig, track)) == std::vector<double> ({0, 8}));
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "automation.setPoints");
    CHECK (volumePoints (rig, track).empty());

    // Redo all the way brings back every state.
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "automation.setPoints");
    CHECK (beatsOf (volumePoints (rig, track)) == std::vector<double> ({0, 8}));
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).size() == 1);
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "automation.setPoints");
    CHECK (beatsOf (volumePoints (rig, track)) == std::vector<double> ({0, 3, 8}));
    CHECK (rig.clipsOf (track).size() == 1);
}

TEST_CASE ("T-107 T-073 edit.undo during a recording with an open value gesture finishes the take, splits the "
           "gesture and undoes the gesture's change so far",
           "[recording][realtime][testdevices][gestures][undo]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    call (rig.dispatcher, "mixer.setVolume", {{"trackId", track}, {"volumeDb", -3.0}});
    vibe::test::pumpMessageLoop (5);
    recordAtLeast (rig, 1.0);

    auto& gestures = rig.dispatcher.context().gestures();
    const auto volume = [&]
    {
        const auto snapshot = rig.project(); // keep the result alive while iterating
        for (const auto& t : snapshot.at ("tracks"))
            if (t.at ("id") == track)
                return t.at ("volumeDb").get<double>();
        FAIL ("no track " << track);
        return 0.0;
    };
    const auto gestureCall = [&] (const std::string& phase, double volumeDb)
    {
        call (rig.dispatcher, "mixer.setVolume",
              {{"trackId", track}, {"volumeDb", volumeDb}, {"gesture", {{"id", "fader"}, {"phase", phase}}}});
        vibe::test::pumpMessageLoop (5);
    };
    gestureCall ("begin", -6.0);
    gestureCall ("update", -9.0);
    CHECK (std::abs (volume() - (-9.0)) < 1e-6);
    CHECK (rig.transport().at ("recording").at ("active") == true);

    // Order: the take becomes its own step, then the gesture's change so far, then edit.undo undoes the latter.
    const auto undone = call (rig.dispatcher, "edit.undo");
    vibe::test::pumpMessageLoop (5);
    CHECK (undone.at ("applied") == true);
    CHECK (undone.value ("description", std::string()) == "mixer.setVolume");
    CHECK (rig.transport().at ("recording").at ("active") == false);
    REQUIRE (rig.clipsOf (track).size() == 1); // the take survives the undo
    CHECK (std::abs (volume() - (-3.0)) < 1e-6);
    CHECK (gestures.size() == 1);
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");

    // The gesture goes on from the restored value and ends as one more step.
    gestureCall ("end", -12.0);
    CHECK (gestures.size() == 0);
    CHECK (std::abs (volume() - (-12.0)) < 1e-6);

    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "mixer.setVolume");
    CHECK (std::abs (volume() - (-3.0)) < 1e-6);
    REQUIRE (rig.clipsOf (track).size() == 1);
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).empty());
    CHECK (std::abs (volume() - (-3.0)) < 1e-6);
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "mixer.setVolume");
    CHECK (std::abs (volume() - (0.0)) < 1e-6);

    // Redo all the way brings back every state.
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "mixer.setVolume");
    CHECK (std::abs (volume() - (-3.0)) < 1e-6);
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).size() == 1);
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "mixer.setVolume");
    CHECK (std::abs (volume() - (-12.0)) < 1e-6);
    CHECK (rig.clipsOf (track).size() == 1);
}

// T-074: MIDI recording (armed MIDI tracks record their MIDI input into a new MIDI clip).
// AC1: injected notes (pitch, velocity, start, length) appear in notes.list with timing error <= 2 ms at 120 BPM.
// AC2: a note still held at the stop ends at the stop position.
// AC3: the take (MIDI alone, and MIDI + audio together) is undoable as one step.
// AC4 (engine side): Recorder::progress() carries the notes recorded so far; the 200 ms notification latency is tested
//      over RPC (tests/rpc/test_recording.py).
// Also: a take replaces existing MIDI clips in its range, a take without notes is an empty clip, save/open.
namespace
{
constexpr double maxTimingErrorSeconds = 0.002; // AC1

/** A MIDI track recording the test MIDI input (ADR-097: "All MIDI Ins" does not forward virtual inputs). */
std::string armedMidiTrack (RecordingRig& rig)
{
    const auto id = call (rig.dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (rig.dispatcher, "track.setInput",
          {{"trackId", id}, {"midiInput", vibe::audio::testMidiInputDeviceId().toStdString()}});
    call (rig.dispatcher, "track.setArmed", {{"trackId", id}, {"armed", true}});
    return id;
}

vibe::audio::TestMidiEvent midiEvent (std::int64_t sampleTime, std::uint8_t status, int pitch, int velocity)
{
    vibe::audio::TestMidiEvent event;
    event.sampleTime = sampleTime;
    event.bytes = {status, static_cast<std::uint8_t> (pitch), static_cast<std::uint8_t> (velocity)};
    event.size = 3;
    return event;
}

/** Queues `events` on the test MIDI input; returns the reference sample (relativeToNow: the current block start). */
std::int64_t inject (RecordingRig& rig, const std::vector<vibe::audio::TestMidiEvent>& events,
                     bool relativeToNow = false)
{
    auto* devices = rig.host.testDevices();
    REQUIRE (devices != nullptr);
    const auto result = devices->midiInput().inject (events, relativeToNow);
    INFO (result.error);
    REQUIRE (result.error.empty());
    return result.referenceSample;
}

/** Waits until `count` more events than `before` were handed to Tracktion. */
void waitDelivered (RecordingRig& rig, std::uint64_t before, std::uint64_t count)
{
    REQUIRE (waitFor ([&] { return rig.host.testDevices()->midiInput().deliveredCount() >= before + count; }));
}

std::optional<std::int64_t> findMarker (const OutputCapture& capture)
{
    const auto* left = capture.buffer().getReadPointer (0);
    for (int i = 0; i < capture.samplesWritten(); ++i)
        if (std::abs (left[i]) > 0.2f)
            return capture.firstStreamSample() + i;
    return std::nullopt;
}

double currentBeat (RecordingRig& rig)
{
    return rig.transport().at ("recording").at ("currentBeat").get<double>();
}

void waitForBeat (RecordingRig& rig, double beat)
{
    REQUIRE (waitFor ([&] { return currentBeat (rig) >= beat; }));
}

std::vector<json> notesOf (RecordingRig& rig, const json& clip)
{
    return call (rig.dispatcher, "notes.list", {{"clipId", clip.at ("id")}}).at ("notes").get<std::vector<json>>();
}

double endOf (const json& clip)
{
    return clip.at ("start").get<double>() + clip.at ("length").get<double>();
}

struct PlayedNote
{
    int pitch = 0;
    int velocity = 0;
    double startBeat = 0.0; ///< on the timeline
    double lengthBeats = 0.0;
};
} // namespace

namespace
{
/** AC1: records injected notes and checks them in notes.list against where the device output put their times. */
void checkRecordedNoteTiming (RecordingRig& rig)
{
    const auto track = armedMidiTrack (rig);
    constexpr double markerBeat = 1.0;
    rig.markerAt (markerBeat); // where timeline beat 1 is in the device stream (as for T-073 AC1)
    OutputCapture capture (static_cast<int> (10 * sampleRate));
    const ScopedTap tap (rig.device(), capture);

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("startBeat") == 0.0);
    std::optional<std::int64_t> marker;
    REQUIRE (waitFor ([&] { return (marker = findMarker (capture)).has_value(); }));

    // Off-grid times and every velocity extreme; two notes overlap. Device stream samples of timeline beats:
    // marker + (beat - markerBeat) * 0.5 s.
    const std::vector<PlayedNote> played{
        {60, 100, 3.0, 1.0}, {64, 1, 3.5, 0.25}, {67, 127, 4.1234, 1.5}, {48, 64, 5.0, 0.0625}, {72, 90, 6.0, 0.7},
    };
    const auto sampleAt = [&] (double beat)
    { return *marker + std::llround ((beat - markerBeat) * secondsPerBeat * sampleRate); };
    std::vector<vibe::audio::TestMidiEvent> events;
    for (const auto& note : played)
    {
        events.push_back (midiEvent (sampleAt (note.startBeat), 0x90, note.pitch, note.velocity));
        events.push_back (midiEvent (sampleAt (note.startBeat + note.lengthBeats), 0x80, note.pitch, 0));
    }
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, events);
    waitDelivered (rig, delivered, events.size());
    waitForBeat (rig, 7.5);
    call (rig.dispatcher, "transport.stop");

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    const auto& clip = clips.front();
    INFO ("clip " << clip.dump() << "\n" << rig.recordStartReport() << "\n" << rig.deviceReport());
    CHECK (clip.at ("kind") == "midi");
    CHECK (std::abs (clip.at ("start").get<double>()) * secondsPerBeat <= 0.001);
    CHECK (clip.at ("noteCount") == played.size());
    const auto notes = notesOf (rig, clip);
    REQUIRE (notes.size() == played.size());
    std::vector<std::string> ids;
    for (std::size_t i = 0; i < played.size(); ++i)
    {
        const auto& note = notes[i];
        const auto& expected = played[i];
        INFO ("note " << note.dump());
        CHECK (note.at ("pitch") == expected.pitch);
        CHECK (note.at ("velocity") == expected.velocity);
        CHECK (note.at ("muted") == false);
        const auto start = clip.at ("start").get<double>() + note.at ("start").get<double>();
        const auto end = start + note.at ("length").get<double>();
        CHECK (std::abs (start - expected.startBeat) * secondsPerBeat <= maxTimingErrorSeconds);
        CHECK (std::abs (end - (expected.startBeat + expected.lengthBeats)) * secondsPerBeat <= maxTimingErrorSeconds);
        CHECK (std::abs (note.at ("length").get<double>() - expected.lengthBeats) * secondsPerBeat <=
               maxTimingErrorSeconds);
        ids.push_back (note.at ("id").get<std::string>());
    }
    // Vibe note ids (Clips.h), usable by the notes.* commands.
    std::sort (ids.begin(), ids.end());
    CHECK (std::unique (ids.begin(), ids.end()) == ids.end());
    CHECK_FALSE (ids.front().empty());
    call (rig.dispatcher, "notes.update",
          {{"clipId", clip.at ("id")}, {"notes", json::array ({{{"id", notes[0].at ("id")}, {"velocity", 10}}})}});
    CHECK (notesOf (rig, clip)[0].at ("velocity") == 10);
}
} // namespace

TEST_CASE (
    "T-074 AC1 injected notes appear in notes.list with pitch, velocity, start and length within 2 ms at 120 BPM",
    "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    checkRecordedNoteTiming (rig);
}

TEST_CASE ("T-074 AC1 the note timing holds with another audio block size (512 samples)",
           "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig (0, 0, 7, 3.0, 512);
    REQUIRE (rig.device().getCurrentBufferSizeSamples() == 512);
    checkRecordedNoteTiming (rig);
}

TEST_CASE ("T-074 AC2 a note still held at the stop ends at the stop position",
           "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = armedMidiTrack (rig);
    call (rig.dispatcher, "transport.setPosition", {{"position", 2.0}});
    call (rig.dispatcher, "transport.record");
    waitForBeat (rig, 2.5);

    // One note played and released, one held (note-on only) until after the stop.
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (2400, 0x90, 50, 70), midiEvent (7200, 0x80, 50, 0), midiEvent (9600, 0x90, 62, 111)},
            true);
    waitDelivered (rig, delivered, 3);
    waitForBeat (rig, currentBeat (rig) + 2.0);
    const auto stopped = call (rig.dispatcher, "transport.pause"); // T-189: keeps the stop position
    const auto stopPosition = stopped.at ("position").get<double>();

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    const auto& clip = clips.front();
    const auto notes = notesOf (rig, clip);
    INFO ("clip " << clip.dump() << " notes " << json (notes).dump() << " stop " << stopPosition);
    REQUIRE (notes.size() == 2);
    CHECK (notes[0].at ("pitch") == 50);
    CHECK (std::abs (notes[0].at ("length").get<double>() - 0.2) * secondsPerBeat <= maxTimingErrorSeconds);
    CHECK (notes[1].at ("pitch") == 62);
    CHECK (notes[1].at ("velocity") == 111);
    // The held note ends exactly where the take (the clip) ends: where the transport stopped recording, as for audio
    // takes. That is the end of the last audio block played; transport.pause reports the frozen play head, which is
    // the start of that block (PlaybackController::stop), so the take ends at most one block (256 samples) after it.
    const auto heldEnd =
        clip.at ("start").get<double>() + notes[1].at ("start").get<double>() + notes[1].at ("length").get<double>();
    CHECK (std::abs (heldEnd - endOf (clip)) * secondsPerBeat <= 1.0e-6);
    const auto blockSeconds = 256.0 / sampleRate;
    CHECK (endOf (clip) * secondsPerBeat >= stopPosition * secondsPerBeat - 1.0e-6);
    CHECK ((endOf (clip) - stopPosition) * secondsPerBeat <= blockSeconds + 1.0e-6);
    CHECK (std::abs (clip.at ("start").get<double>() - 2.0) * secondsPerBeat <= 0.001);

    // The key released later does not reach the finished clip, and a new recording is not affected by it.
    const auto deliveredOff = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (0, 0x80, 62, 0)}, true);
    waitDelivered (rig, deliveredOff, 1);
    CHECK (notesOf (rig, clip) == notes);
}

TEST_CASE ("T-074 AC3 a MIDI take is undoable and redoable as one step", "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = armedMidiTrack (rig);
    const auto historyBefore = call (rig.dispatcher, "edit.getHistory");

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    call (rig.dispatcher, "transport.record");
    waitForBeat (rig, 0.5);
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig,
            {midiEvent (0, 0x90, 60, 100), midiEvent (4800, 0x80, 60, 0), midiEvent (9600, 0x90, 61, 100),
             midiEvent (14400, 0x80, 61, 0)},
            true);
    waitDelivered (rig, delivered, 4);
    waitForBeat (rig, currentBeat (rig) + 1.0);
    call (rig.dispatcher, "transport.stop");

    const auto take = rig.clipsOf (track);
    REQUIRE (take.size() == 1);
    const auto notes = notesOf (rig, take[0]);
    CHECK (notes.size() == 2);
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (track).empty());
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == historyBefore.at ("undoDescription"));
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "transport.record");
    REQUIRE (rig.clipsOf (track) == take);
    CHECK (notesOf (rig, take[0]) == notes);
}

TEST_CASE ("T-074 AC3 a take of an audio and a MIDI track together is one undo step",
           "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    const auto midi = armedMidiTrack (rig);
    const auto historyBefore = call (rig.dispatcher, "edit.getHistory");

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    const auto started = call (rig.dispatcher, "transport.record");
    CHECK (started.at ("recording").at ("trackIds") == json::array ({audio, midi}));
    waitForBeat (rig, 0.5);
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (0, 0x90, 60, 100), midiEvent (4800, 0x80, 60, 0)}, true);
    waitDelivered (rig, delivered, 2);
    waitForBeat (rig, currentBeat (rig) + 1.0);
    call (rig.dispatcher, "transport.stop");

    const auto audioClips = rig.clipsOf (audio);
    const auto midiClips = rig.clipsOf (midi);
    REQUIRE (audioClips.size() == 1);
    REQUIRE (midiClips.size() == 1);
    CHECK (audioClips[0].at ("kind") == "audio");
    CHECK (midiClips[0].at ("kind") == "midi");
    CHECK (std::abs (audioClips[0].at ("start").get<double>() - midiClips[0].at ("start").get<double>()) < 1.0e-6);
    CHECK (notesOf (rig, midiClips[0]).size() == 1);

    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (audio).empty());
    CHECK (rig.clipsOf (midi).empty());
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == historyBefore.at ("undoDescription"));
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (audio) == audioClips);
    CHECK (rig.clipsOf (midi) == midiClips);
}

TEST_CASE ("T-125 AC3 live notes during a recording are not in the take and leave the project clean",
           "[recording][midi][livenotes][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = armedMidiTrack (rig);
    call (rig.dispatcher, "device.addInstrument", {{"trackId", track}});
    const auto other =
        call (rig.dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    call (rig.dispatcher, "device.addInstrument", {{"trackId", other}});
    call (rig.dispatcher, "project.save", {{"path", pathOf (rig.files.file ("Preview.vibe"))}});
    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    call (rig.dispatcher, "transport.record");
    waitForBeat (rig, 0.5);
    REQUIRE (rig.project().at ("dirty") == false);
    const auto history = call (rig.dispatcher, "edit.getHistory");

    // Previews on the armed and on another track, of both kinds; they are heard.
    OutputCapture capture (static_cast<int> (0.5 * sampleRate));
    {
        const ScopedTap tap (rig.device(), capture);
        call (rig.dispatcher, "track.noteOn", {{"trackId", track}, {"pitch", 72}});
        call (rig.dispatcher, "track.playNote", {{"trackId", track}, {"pitch", 74}, {"seconds", 0.2}});
        call (rig.dispatcher, "track.playNote", {{"trackId", other}, {"pitch", 76}, {"seconds", 0.2}});
        REQUIRE (waitFor ([&] { return capture.samplesWritten() >= capture.buffer().getNumSamples(); }));
    }
    CHECK (capture.buffer().getMagnitude (0, 0, capture.buffer().getNumSamples()) > 0.02f);

    // A note from the MIDI input, played while the preview is held, is recorded.
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (2400, 0x90, 50, 70), midiEvent (7200, 0x80, 50, 0)}, true);
    waitDelivered (rig, delivered, 2);
    waitForBeat (rig, currentBeat (rig) + 1.0);
    CHECK (call (rig.dispatcher, "track.noteOff", {{"trackId", track}, {"pitch", 72}}).at ("stopped") == true);
    waitForBeat (rig, currentBeat (rig) + 0.5);

    CHECK (rig.transport().at ("recording").at ("active") == true);
    CHECK (rig.project().at ("dirty") == false);
    CHECK (call (rig.dispatcher, "edit.getHistory") == history);
    call (rig.dispatcher, "transport.stop");

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    const auto notes = notesOf (rig, clips.front());
    INFO (json (notes).dump());
    REQUIRE (notes.size() == 1);
    CHECK (notes[0].at ("pitch") == 50);
    CHECK (rig.clipsOf (other).empty());
}

TEST_CASE ("T-122 grouping and ungrouping the recorded tracks does not end or damage an audio and a MIDI take",
           "[recording][midi][tracks][groups][realtime][testdevices]")
{
    RecordingRig rig;
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    const auto midi = armedMidiTrack (rig);
    const auto recorded = json::array ({audio, midi});

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("trackIds") == recorded);
    waitForBeat (rig, 0.5);

    // A note held through all changes below, and one short note every half beat.
    constexpr double beatSamples = secondsPerBeat * sampleRate;
    constexpr double heldBeats = 5.0;
    const auto at = [] (double beat) { return static_cast<std::int64_t> (std::llround (beat * beatSamples)); };
    std::vector<vibe::audio::TestMidiEvent> events{midiEvent (0, 0x90, 40, 100)};
    constexpr int shortNotes = 9;
    for (int i = 0; i < shortNotes; ++i)
    {
        events.push_back (midiEvent (at (0.5 + 0.5 * i), 0x90, 60 + i, 90));
        events.push_back (midiEvent (at (0.75 + 0.5 * i), 0x80, 60 + i, 0));
    }
    events.push_back (midiEvent (at (heldBeats), 0x80, 40, 0));
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, events, true);
    const auto firstBeat = currentBeat (rig);

    std::string group;
    const auto groupTracks = [&] {
        group =
            call (rig.dispatcher, "track.group", {{"trackIds", recorded}}).at ("group").at ("id").get<std::string>();
    };
    const auto ungroup = [&] { call (rig.dispatcher, "track.ungroup", {{"trackId", group}}); };
    // The take also ends well inside a group: the last change groups the tracks again.
    const std::vector<std::function<void()>> changes{groupTracks, ungroup, groupTracks};
    double beat = firstBeat + 1.1;
    for (const auto& change : changes)
    {
        waitForBeat (rig, beat);
        change();
        const auto recording = rig.transport().at ("recording");
        CHECK (recording.at ("active") == true);
        CHECK (recording.at ("trackIds") == recorded);
        beat += 1.2;
    }
    CHECK (rig.host.testDevices()->midiInput().deliveredCount() < delivered + events.size()); // still being played
    waitDelivered (rig, delivered, events.size());
    waitForBeat (rig, firstBeat + heldBeats + 1.0);
    const auto stopPosition = call (rig.dispatcher, "transport.stop").at ("position").get<double>();

    const auto audioClips = rig.clipsOf (audio);
    const auto midiClips = rig.clipsOf (midi);
    REQUIRE (audioClips.size() == 1);
    REQUIRE (midiClips.size() == 1);
    for (const auto& clip : {audioClips[0], midiClips[0]})
    {
        INFO ("clip " << clip.dump() << " stop " << stopPosition);
        CHECK (std::abs (clip.at ("start").get<double>()) * secondsPerBeat <= 0.001);
        CHECK (endOf (clip) >= stopPosition - 0.05);
    }

    // Audio: no gap or jump. MIDI: every note, with the timing it was played with.
    checkContiguousTake (readAll (rig.audioFileOf (audioClips[0])), rig.source, 0, rig.deviceReport());
    const auto notes = notesOf (rig, midiClips[0]);
    INFO ("notes " << json (notes).dump());
    REQUIRE (notes.size() == 1 + shortNotes);
    CHECK (notes[0].at ("pitch") == 40);
    CHECK (std::abs (notes[0].at ("length").get<double>() - heldBeats) * secondsPerBeat <= maxTimingErrorSeconds);
    for (int i = 0; i < shortNotes; ++i)
    {
        const auto& note = notes[static_cast<std::size_t> (i + 1)];
        const auto sinceFirst = note.at ("start").get<double>() - notes[0].at ("start").get<double>();
        CHECK (note.at ("pitch") == 60 + i);
        CHECK (std::abs (sinceFirst - (0.5 + 0.5 * i)) * secondsPerBeat <= maxTimingErrorSeconds);
        CHECK (std::abs (note.at ("length").get<double>() - 0.25) * secondsPerBeat <= maxTimingErrorSeconds);
    }

    // The take is one undo step of its own, after those of the grouping; the takes come back into the group.
    const auto finished = rig.project().at ("tracks");
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (rig.clipsOf (audio).empty());
    CHECK (rig.clipsOf (midi).empty());
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "track.group");
    CHECK (call (rig.dispatcher, "edit.redo").at ("description") == "transport.record");
    CHECK (rig.project().at ("tracks") == finished);
}

TEST_CASE ("T-124 duplicating the recorded tracks does not end or damage the takes; the copies are not recorded",
           "[recording][midi][tracks][realtime][testdevices]")
{
    RecordingRig rig;
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    const auto midi = armedMidiTrack (rig);
    for (const auto& track : {audio, midi})
        call (rig.dispatcher, "track.setColor", {{"trackId", track}, {"color", "#102030"}});
    const auto recorded = json::array ({audio, midi});
    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    call (rig.dispatcher, "transport.record");
    waitForBeat (rig, 1.0);

    const auto copies = call (rig.dispatcher, "track.duplicate", {{"trackIds", recorded}}).at ("tracks");
    REQUIRE (copies.size() == 2);
    for (const auto& copy : copies)
    {
        CHECK (copy.at ("armed") == false);
        CHECK (copy.contains ("input"));
        CHECK (copy.at ("clips").empty());
    }
    waitForBeat (rig, 3.0);
    const auto recording = rig.transport().at ("recording");
    CHECK (recording.at ("active") == true);
    CHECK (recording.at ("trackIds") == recorded);
    const auto stopPosition = call (rig.dispatcher, "transport.stop").at ("position").get<double>();

    for (const auto& track : {audio, midi})
    {
        const auto clips = rig.clipsOf (track);
        REQUIRE (clips.size() == 1);
        CHECK (endOf (clips[0]) >= stopPosition - 0.05);
        CHECK (clips[0].at ("color") == "#102030"); // recorded clips get the track's colour
    }
    checkContiguousTake (readAll (rig.audioFileOf (rig.clipsOf (audio)[0])), rig.source, 0, rig.deviceReport());
    for (const auto& copy : copies)
        CHECK (rig.clipsOf (copy.at ("id")).empty());
}

TEST_CASE ("T-124 duplicating a nested group with a recorded track, and deleting the copy, keep the take",
           "[recording][tracks][groups][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    const auto inner = call (rig.dispatcher, "track.group", {{"trackIds", {track}}}).at ("group").at ("id");
    const auto outer = call (rig.dispatcher, "track.group", {{"trackIds", {inner}}}).at ("group").at ("id");
    recordAtLeast (rig, 0.5);

    const auto copies = call (rig.dispatcher, "track.duplicate", {{"trackIds", {outer}}}).at ("tracks");
    REQUIRE (copies.size() == 3);
    CHECK (copies.at (2).at ("armed") == false);
    CHECK (copies.at (2).at ("clips").empty());
    waitForBeat (rig, 1.5);
    call (rig.dispatcher, "track.delete", {{"trackId", copies.at (0).at ("id")}});
    waitForBeat (rig, 2.0);
    CHECK (rig.transport().at ("recording").at ("active") == true);
    call (rig.dispatcher, "transport.stop");

    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    CHECK (clips[0].at ("length").get<double>() >= 1.9);
    checkContiguousTake (readAll (rig.audioFileOf (clips[0])), rig.source, 0, rig.deviceReport());
}

TEST_CASE ("T-123 moving a recorded track into and out of a group keeps the take; deleting its group finishes it",
           "[recording][tracks][groups][undo][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = rig.armedTrack (json::array ({"Test In 1"}));
    const auto other = call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    const auto inner = call (rig.dispatcher, "track.group", {{"trackIds", {other}}}).at ("group").at ("id");
    const auto outer = call (rig.dispatcher, "track.group", {{"trackIds", {inner}}}).at ("group").at ("id");
    const auto isActive = [&] { return rig.transport().at ("recording").at ("active") == true; };
    const auto move = [&] (int index, const json& group)
    { return json{{"trackId", track}, {"index", index}, {"parentId", group}}; };
    recordAtLeast (rig, 0.5);
    call (rig.dispatcher, "track.move", move (2, inner));
    waitForBeat (rig, 1.0);
    CHECK (isActive());

    SECTION ("the group is deleted")
    {
        call (rig.dispatcher, "track.move", move (0, nullptr));
        waitForBeat (rig, 1.5);
        call (rig.dispatcher, "track.move", move (2, inner));
        CHECK (isActive());
        waitForBeat (rig, 2.0);
        call (rig.dispatcher, "track.delete", {{"trackId", outer}});
    }
    SECTION ("one batch moves it into the group and deletes the group")
    {
        call (rig.dispatcher, "track.move", move (0, nullptr));
        waitForBeat (rig, 2.0);
        CHECK (isActive());
        call (rig.dispatcher, "edit.batch",
              {{"commands", json::array ({{{"method", "track.move"}, {"params", move (2, inner)}},
                                          {{"method", "track.delete"}, {"params", {{"trackId", outer}}}}})}});
    }
    CHECK_FALSE (isActive());
    CHECK_FALSE (hasTrack (rig, track));
    call (rig.dispatcher, "transport.stop");

    // The take was finished first, as a step of its own; undoing the deletion brings the track back with it.
    call (rig.dispatcher, "edit.undo");
    REQUIRE (hasTrack (rig, track));
    const auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    CHECK (clips[0].at ("length").get<double>() >= 1.9);
    checkContiguousTake (readAll (rig.audioFileOf (clips[0])), rig.source, 0, rig.deviceReport());
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
}

TEST_CASE ("T-074 AC4 the recording progress carries the notes recorded so far per MIDI track",
           "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    const auto midi = armedMidiTrack (rig);
    auto& recorder = rig.dispatcher.context().project()->recorder();

    call (rig.dispatcher, "transport.setPosition", {{"position", 4.0}});
    call (rig.dispatcher, "transport.record");
    waitForBeat (rig, 4.25);
    auto progress = recorder.progress();
    REQUIRE (progress.has_value());
    REQUIRE (progress->takes.size() == 2);
    CHECK (progress->takes[0].trackId == audio);
    CHECK_FALSE (progress->takes[0].notes.has_value()); // audio: no notes
    CHECK (progress->takes[1].trackId == midi);
    REQUIRE (progress->takes[1].notes.has_value());
    CHECK (progress->takes[1].notes->empty());

    // A released note and a held one.
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (0, 0x90, 60, 100), midiEvent (4800, 0x80, 60, 0), midiEvent (9600, 0x90, 67, 33)}, true);
    waitDelivered (rig, delivered, 3);
    vibe::test::pumpMessageLoop (100);
    progress = recorder.progress();
    REQUIRE (progress.has_value());
    const auto& take = progress->takes[1];
    REQUIRE (take.notes.has_value());
    REQUIRE (take.notes->size() == 2);
    const auto& released = (*take.notes)[0];
    const auto& held = (*take.notes)[1];
    CHECK (released.pitch == 60);
    CHECK (released.velocity == 100);
    CHECK_FALSE (released.held);
    CHECK (std::abs (released.length - 0.2) * secondsPerBeat <= maxTimingErrorSeconds);
    CHECK (std::abs (held.start - released.start - 0.4) * secondsPerBeat <= maxTimingErrorSeconds);
    CHECK (held.pitch == 67);
    CHECK (held.velocity == 33);
    CHECK (held.held);
    // A held note grows up to the playhead.
    CHECK (std::abs (take.start + held.start + held.length - progress->currentBeat) < 1.0e-6);
    CHECK (released.start >= 0.0);
    CHECK (take.start + released.start <= progress->currentBeat);
    // The serialised notification (generated types): notes present only on the MIDI take.
    const json serialised = *progress;
    CHECK_FALSE (serialised.at ("takes")[0].contains ("notes"));
    CHECK (serialised.at ("takes")[1].at ("notes").size() == 2);

    const auto releasedStart = released.start;
    call (rig.dispatcher, "transport.stop");
    CHECK_FALSE (recorder.progress().has_value());
    const auto clips = rig.clipsOf (midi);
    REQUIRE (clips.size() == 1);
    const auto notes = notesOf (rig, clips[0]);
    REQUIRE (notes.size() == 2);
    // The progress showed what the clip got.
    CHECK (std::abs (notes[0].at ("start").get<double>() - releasedStart) * secondsPerBeat <= maxTimingErrorSeconds);
}

TEST_CASE ("T-074 a MIDI take replaces the MIDI clips in its range and undo brings them back",
           "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = armedMidiTrack (rig);
    const auto existing =
        call (rig.dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0.0}, {"length", 16.0}})
            .at ("clip")
            .at ("id");
    call (rig.dispatcher, "notes.add",
          {{"clipId", existing},
           {"notes", json::array ({{{"pitch", 40}, {"start", 0.0}, {"length", 1.0}},
                                   {{"pitch", 41}, {"start", 4.0}, {"length", 1.0}},
                                   {{"pitch", 42}, {"start", 12.0}, {"length", 1.0}}})}});
    const auto before = rig.clipsOf (track);

    call (rig.dispatcher, "transport.setPosition", {{"position", 2.0}});
    call (rig.dispatcher, "transport.record");
    waitForBeat (rig, 2.5);
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (0, 0x90, 70, 100), midiEvent (4800, 0x80, 70, 0)}, true);
    waitDelivered (rig, delivered, 2);
    waitForBeat (rig, 6.0);
    call (rig.dispatcher, "transport.stop");

    const auto after = rig.clipsOf (track);
    INFO (json (after).dump());
    REQUIRE (after.size() == 3); // split: 0..2, the take, the rest (no overdub into the existing clip)
    const auto takeIt = std::find_if (after.begin(), after.end(), [&] (const json& c)
                                      { return std::abs (c.at ("start").get<double>() - 2.0) < 0.01; });
    REQUIRE (takeIt != after.end());
    const auto takeNotes = notesOf (rig, *takeIt);
    REQUIRE (takeNotes.size() == 1);
    CHECK (takeNotes[0].at ("pitch") == 70);
    for (const auto& clip : after)
        if (&clip != &*takeIt)
            CHECK ((endOf (clip) <= 2.0 + 1e-6 || clip.at ("start").get<double>() >= endOf (*takeIt) - 1e-6));

    call (rig.dispatcher, "edit.undo");
    CHECK (rig.clipsOf (track) == before);
    CHECK (call (rig.dispatcher, "notes.list", {{"clipId", existing}}).at ("notes").size() == 3);
}

TEST_CASE ("T-074 a MIDI take without notes becomes an empty clip named like a take; takes survive save and open",
           "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = armedMidiTrack (rig);
    call (rig.dispatcher, "track.rename", {{"trackId", track}, {"name", "Keys"}});
    rig.recordFor (0.0, 2.0);
    auto clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 1);
    CHECK (clips[0].at ("kind") == "midi");
    CHECK (clips[0].at ("name") == "Keys Take 1");
    CHECK (clips[0].at ("noteCount") == 0);
    CHECK (clips[0].at ("length").get<double>() >= 2.0 - 0.05);
    CHECK (call (rig.dispatcher, "edit.getHistory").at ("undoDescription") == "transport.record");

    // A second take with a note, then save and open.
    call (rig.dispatcher, "transport.setPosition", {{"position", 8.0}});
    call (rig.dispatcher, "transport.record");
    waitForBeat (rig, 8.5);
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (0, 0x90, 72, 99), midiEvent (2400, 0x80, 72, 0)}, true);
    waitDelivered (rig, delivered, 2);
    waitForBeat (rig, currentBeat (rig) + 0.5);
    call (rig.dispatcher, "transport.stop");
    clips = rig.clipsOf (track);
    REQUIRE (clips.size() == 2);
    CHECK (clips[1].at ("name") == "Keys Take 2");
    const auto notes = notesOf (rig, clips[1]);
    REQUIRE (notes.size() == 1);

    const auto folder = rig.files.file ("Midi.vibe");
    call (rig.dispatcher, "project.save", {{"path", pathOf (folder)}});
    call (rig.dispatcher, "project.new");
    call (rig.dispatcher, "project.open", {{"path", pathOf (folder)}});
    CHECK (rig.clipsOf (track) == clips);
    CHECK (notesOf (rig, clips[1]) == notes);
}

TEST_CASE ("T-074 a MIDI take keeps only notes with a length that start inside the clip", "[recording][midi]")
{
    const auto note = [] (std::int64_t pitch, double start, double length)
    {
        vibe::schema::NoteInput input;
        input.pitch = pitch;
        input.start = start;
        input.length = length;
        input.velocity = 100;
        return input;
    };
    // Note-ons Tracktion stamped after the take end (start at or beyond the clip length) and zero-length notes go.
    const auto kept = vibe::model::notesInsideTake (
        {note (60, 0.0, 1.0), note (61, 3.5, 2.0), note (62, 4.0, 0.5), note (63, 4.25, 0.5), note (64, 1.0, 0.0)},
        4.0);
    std::vector<std::int64_t> pitches;
    for (const auto& input : kept)
        pitches.push_back (input.pitch);
    CHECK (pitches == std::vector<std::int64_t> ({60, 61}));
    // A note may extend beyond the clip end (as for any MIDI clip; Tracktion already ends held notes there).
    REQUIRE (kept.size() == 2);
    CHECK (std::abs (kept[1].length - 2.0) < 1e-12);
}

// T-110: recording robust to Tracktion's device-list rebuilds.
// AC2: a device-list rebuild during a recording ends the take with a project.changed that says why.
// AC1 (Windows CI evidence) is the repeat step in .github/workflows/ci.yml; the cause it had there (a second, late
// MIDI device-list update after start-up) is covered by the start-up test below.
namespace
{
constexpr const char* midiDeviceUpdateLog = "Updating MIDI I/O devices"; // DeviceManager::applyNewMidiDeviceList
} // namespace

TEST_CASE ("T-110 AC2 a device-list rebuild during a recording ends the take and project.changed says why",
           "[recording][midi][realtime][testdevices]")
{
    RecordingRig rig;
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    const auto midi = armedMidiTrack (rig);
    call (rig.dispatcher, "mixer.setVolume", {{"trackId", audio}, {"volumeDb", -3.0}});
    const auto history = call (rig.dispatcher, "edit.getHistory");
    const auto dirty = call (rig.dispatcher, "project.get").at ("dirty");
    recordAtLeast (rig, 1.0);
    const auto delivered = rig.host.testDevices()->midiInput().deliveredCount();
    inject (rig, {midiEvent (0, 0x90, 60, 100)}, true); // a held note: the MIDI take is not empty
    waitDelivered (rig, delivered, 1);
    REQUIRE (waitFor (
        [&]
        {
            const auto progress = rig.dispatcher.context().project()->recorder().progress();
            return progress && progress->takes.size() == 2 && progress->takes[1].notes &&
                   !progress->takes[1].notes->empty();
        }));
    CHECK (rig.dispatcher.takeEngineChanges().empty());

    // A MIDI device is plugged in: Tracktion rebuilds its device lists (DeviceManager::applyNewMidiDeviceList ->
    // clearAllContextDevices), which discards the recordings in progress.
    vibe::test::ScopedLogCapture log;
    auto& devices = rig.host.engine().getDeviceManager();
    REQUIRE (devices.createVirtualMidiDevice ("T-110 hotplug").wasOk());
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("active") == false; }));
    vibe::test::pumpMessageLoop (50);
    CHECK (log.count (midiDeviceUpdateLog) >= 1); // the rebuild really happened

    // One project.changed, cause transport.record, that says why.
    const auto changes = rig.dispatcher.takeEngineChanges();
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].cause == "transport.record");
    REQUIRE (changes[0].reason.has_value());
    CHECK (changes[0].reason->code == vibe::schema::ProjectChangeReasonCode::devicesChanged);
    const auto notification = json::parse (
        vibe::rpc::makeProjectChangedNotification (rig.dispatcher, changes[0].cause, 7, changes[0].reason));
    INFO (notification.dump());
    CHECK (notification.at ("method") == "project.changed");
    CHECK (notification.at ("params").at ("cause") == "transport.record");
    CHECK (notification.at ("params").at ("reason").at ("code") == "devicesChanged");
    const auto message = notification.at ("params").at ("reason").at ("message").get<std::string>();
    CHECK (message.find ("device") != std::string::npos);
    CHECK (message.find ("nothing of it was kept") != std::string::npos);
    CHECK (rig.dispatcher.takeEngineChanges().empty());

    // The take ended cleanly: nothing half-made (no clip, not even an empty MIDI take; no undo step), no recorded
    // file left behind. (Playback itself may go on: PlaybackController restarts a transport Tracktion stopped.)
    CHECK (rig.transport().at ("recording").at ("active") == false);
    CHECK (rig.clipsOf (audio).empty());
    CHECK (rig.clipsOf (midi).empty());
    CHECK (call (rig.dispatcher, "edit.getHistory") == history);
    CHECK (call (rig.dispatcher, "project.get").at ("dirty") == dirty);
    const auto audioFolder = rig.dispatcher.context().project()->audioRoot().getChildFile ("audio");
    CHECK (audioFolder.findChildFiles (juce::File::findFiles, false, "recording*").isEmpty());

    // Recording again works (the rebuild is over) and keeps its take.
    const auto stopped = rig.recordFor (0.0, 1.0);
    CHECK (stopped.at ("recording").at ("active") == false);
    CHECK (rig.clipsOf (audio).size() == 1);
    CHECK (rig.clipsOf (midi).size() == 1);
    CHECK (rig.dispatcher.takeEngineChanges().empty());
}

TEST_CASE ("T-110 review 1 a take a rebuild discarded just before a command stops it keeps nothing and says why",
           "[recording][midi][realtime][testdevices]")
{
    // A rebuild first releases the inputs (EditPlaybackContext::clearNodes: their recordings are discarded);
    // Tracktion's transport timer stops the transport a tick later. A command that finishes the take in between (here
    // transport.stop) must not make clips (not even an empty MIDI take) and must report devicesChanged.
    RecordingRig rig;
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    const auto midi = armedMidiTrack (rig);
    const auto history = call (rig.dispatcher, "edit.getHistory");
    recordAtLeast (rig, 1.0);
    CHECK (rig.dispatcher.takeEngineChanges().empty());

    auto* context = rig.dispatcher.context().project()->edit().getTransport().getCurrentPlaybackContext();
    REQUIRE (context != nullptr);
    context->clearNodes(); // what DeviceManager::clearAllContextDevices does first
    const auto stopped = call (rig.dispatcher, "transport.stop"); // before any timer runs
    CHECK (stopped.at ("recording").at ("active") == false);

    const auto changes = rig.dispatcher.takeEngineChanges();
    REQUIRE (changes.size() == 1);
    REQUIRE (changes[0].reason.has_value());
    CHECK (changes[0].reason->code == vibe::schema::ProjectChangeReasonCode::devicesChanged);
    CHECK (rig.clipsOf (audio).empty());
    CHECK (rig.clipsOf (midi).empty());
    CHECK (call (rig.dispatcher, "edit.getHistory") == history);
}

TEST_CASE ("T-156 AC3 a take Tracktion ends on its own does not store a preview", "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    const auto track = armedMidiTrack (rig);
    const auto clip = call (rig.dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 64}})
                          .at ("clip")
                          .at ("id");
    auto notes = json::array();
    for (int i = 0; i < 64; ++i)
        notes.push_back ({{"pitch", 60}, {"start", i}, {"length", 0.5}, {"velocity", 80}});
    call (rig.dispatcher, "notes.add", {{"clipId", clip}, {"notes", notes}});
    const auto original = call (rig.dispatcher, "notes.list", {{"clipId", clip}});
    const auto humanize = [&] (double amount, const char* phase)
    {
        call (rig.dispatcher, "notes.humanize",
              {{"clipId", clip}, {"amount", amount}, {"gesture", {{"id", "h"}, {"phase", phase}}}});
    };
    humanize (1.0, "begin");
    REQUIRE (call (rig.dispatcher, "notes.list", {{"clipId", clip}}) != original);

    // The take is in the middle of the clip: what is behind it becomes a clip of its own.
    call (rig.dispatcher, "transport.setPosition", {{"position", 4.0}});
    call (rig.dispatcher, "transport.record");
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 5.0; }));
    const auto handles = tracktion::TransportControl::restartAllTransports (rig.host.engine(), false);
    vibe::test::pumpMessageLoop (50);
    REQUIRE (rig.transport().at ("recording").at ("active") == false);
    REQUIRE (rig.clipsOf (track).size() == 3);
    CHECK_FALSE (rig.dispatcher.context().previews().empty());

    humanize (0.0, "end");
    std::size_t left = 0;
    for (const auto& part : rig.clipsOf (track))
    {
        const auto listed = call (rig.dispatcher, "notes.list", {{"clipId", part.at ("id")}}).at ("notes");
        for (const auto& note : listed)
        {
            CHECK (note.at ("velocity") == 80);
            CHECK (note.at ("length") == 0.5);
            ++left;
        }
    }
    CHECK (left > 32);
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");
    CHECK (call (rig.dispatcher, "notes.list", {{"clipId", clip}}) == original);
}

TEST_CASE ("T-110 Tracktion's periodic MIDI device scan pauses during a take and resumes after it",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    rig.armedTrack (json::array ({"Test In 1"}));
    auto& devices = rig.host.engine().getDeviceManager();
    auto& storage = rig.host.engine().getPropertyStorage();
    const auto interval = devices.getMidiDeviceScanIntervalSeconds();
    REQUIRE (interval > 0);

    recordAtLeast (rig, 0.5);
    // A MIDI hotplug found by the scan would rebuild the device lists and discard the take: no scan while recording.
    CHECK (devices.getMidiDeviceScanIntervalSeconds() == 0);
    // Only the running scan pauses: the stored setting stays (also if the engine crashed now).
    CHECK (static_cast<int> (storage.getProperty (tracktion::SettingID::midiScanIntervalSeconds)) == interval);

    call (rig.dispatcher, "transport.stop");
    CHECK (devices.getMidiDeviceScanIntervalSeconds() == interval);

    // Also when Tracktion ends the take on its own.
    recordAtLeast (rig, 0.5);
    CHECK (devices.getMidiDeviceScanIntervalSeconds() == 0);
    const auto handles = tracktion::TransportControl::restartAllTransports (rig.host.engine(), false);
    vibe::test::pumpMessageLoop (50);
    REQUIRE (rig.transport().at ("recording").at ("active") == false);
    CHECK (devices.getMidiDeviceScanIntervalSeconds() == interval);
}

TEST_CASE ("T-110 start-up makes one MIDI device-list update and leaves the MIDI outputs disabled",
           "[recording][realtime][testdevices]")
{
    // Every MIDI device-list update discards a recording in progress. Tracktion used to update a second time, late,
    // after start-up: when it picked a default MIDI input (all platforms) and when a MIDI output failed to open
    // (Windows CI: "Microsoft GS Wavetable Synth"), so a recording started right after start-up could be lost.
    vibe::test::ScopedLogCapture log;
    RecordingRig rig;
    auto& devices = rig.host.engine().getDeviceManager();
    vibe::test::pumpMessageLoop (500); // a second update would follow the first within a few ms
    CHECK (log.count (midiDeviceUpdateLog) == 1);
    for (int i = 0; i < devices.getNumMidiOutDevices(); ++i)
    {
        auto* output = devices.getMidiOutDevice (i);
        REQUIRE (output != nullptr);
        INFO (output->getName());
        CHECK_FALSE (output->isEnabled());
    }
    CHECK (devices.getDefaultMidiInDeviceID() == "all_midi_in");
}

namespace
{
/** A 32-bit float mono WAV of `frames` frames (value i / frames) written by JUCE's WAV writer with Tracktion's
    recording metadata (a bext chunk before the data chunk). */
juce::File writeFloatWav (const juce::File& file, int frames)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    juce::WavAudioFormat wav;
    juce::StringPairArray metadata;
    metadata.set (juce::WavAudioFormat::bwavTimeReference, "48000");
    auto stream = std::make_unique<juce::FileOutputStream> (file);
    std::unique_ptr<juce::AudioFormatWriter> writer (
        wav.createWriterFor (stream.get(), sampleRate, 1, 32, metadata, 0));
    REQUIRE (writer != nullptr);
    juce::ignoreUnused (stream.release()); // owned by the writer now
    juce::AudioBuffer<float> buffer (1, frames);
    for (int i = 0; i < frames; ++i)
        buffer.setSample (0, i, static_cast<float> (i) / static_cast<float> (frames));
    REQUIRE (writer->writeFromAudioSampleBuffer (buffer, 0, frames));
    writer.reset(); // closes the file: a complete header
    return file;
}

/** Overwrites the RIFF and data sizes with what JUCE's writer puts there when it opens the file (no samples yet)
    and appends `extraBytes` of a frame that was being written: the file as a crash leaves it. */
void makeUnfinished (const juce::File& file, int extraBytes)
{
    juce::MemoryBlock bytes;
    REQUIRE (file.loadFileAsData (bytes));
    auto* data = static_cast<char*> (bytes.getData());
    const auto size = static_cast<std::int64_t> (bytes.getSize());
    std::int64_t position = 12;
    std::int64_t dataSizeAt = -1;
    while (position + 8 <= size)
    {
        std::uint32_t chunkSize = 0;
        std::memcpy (&chunkSize, data + position + 4, 4);
        if (std::memcmp (data + position, "data", 4) == 0)
        {
            dataSizeAt = position + 4;
            break;
        }
        position += 8 + chunkSize + (chunkSize & 1u);
    }
    REQUIRE (dataSizeAt > 0);
    const std::uint32_t riffSize = static_cast<std::uint32_t> (dataSizeAt + 4 - 8);
    const std::uint32_t zero = 0;
    std::memcpy (data + 4, &riffSize, 4);
    std::memcpy (data + dataSizeAt, &zero, 4);
    bytes.append ("\x01\x02\x03", static_cast<size_t> (extraBytes));
    REQUIRE (file.replaceWithData (bytes.getData(), bytes.getSize()));
}
} // namespace

TEST_CASE ("T-108 AC1 a partial recording's WAV header is repaired to the complete frames on disk", "[recording]")
{
    const juce::TemporaryFile folder;
    const auto file = writeFloatWav (folder.getFile().getChildFile ("audio").getChildFile ("recording_1.wav"), 4800);
    makeUnfinished (file, 3);
    {
        // JUCE (and so Tracktion) reads the unfinished file as empty.
        const auto reader = vibe::model::createAudioFileReader (file);
        REQUIRE ((reader == nullptr || reader->lengthInSamples == 0));
    }

    const auto unfinishedSize = file.getSize();
    const auto seconds = vibe::model::partialRecordingSeconds (file);
    REQUIRE (seconds.has_value());
    CHECK (std::abs (*seconds - 0.1) < 1e-12);
    CHECK (file.getSize() == unfinishedSize); // reading changed nothing

    REQUIRE (vibe::model::finishPartialRecording (file));
    CHECK (file.getSize() == unfinishedSize - 3); // the partial frame is cut off
    const auto reader = vibe::model::createAudioFileReader (file);
    REQUIRE (reader != nullptr);
    CHECK (reader->lengthInSamples == 4800);
    juce::AudioBuffer<float> read (1, 4800);
    REQUIRE (reader->read (&read, 0, 4800, 0, true, false));
    CHECK (std::abs (read.getSample (0, 2400) - 0.5f) < 1e-7f); // float samples: bit exact
    CHECK (std::abs (read.getSample (0, 4799) - 4799.0f / 4800.0f) < 1e-7f);

    // Complete files stay as they are.
    const auto before = file.getSize();
    REQUIRE (vibe::model::finishPartialRecording (file));
    CHECK (file.getSize() == before);
}

TEST_CASE ("T-108 AC2 only files named like a recording in progress count as partial recordings", "[recording]")
{
    const juce::File audio = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("audio");
    CHECK (vibe::model::isRecordingFile (audio.getChildFile ("recording_1.wav")));
    CHECK (vibe::model::isRecordingFile (audio.getChildFile ("recording_12.wav")));
    CHECK_FALSE (vibe::model::isRecordingFile (audio.getChildFile ("recording_.wav")));
    CHECK_FALSE (vibe::model::isRecordingFile (audio.getChildFile ("recording_1.flac")));
    CHECK_FALSE (vibe::model::isRecordingFile (audio.getChildFile ("song.wav")));
    CHECK_FALSE (vibe::model::isRecordingFile (audio.getChildFile ("recording_1x.wav")));
    CHECK_FALSE (vibe::model::isRecordingFile (audio.getSiblingFile ("other").getChildFile ("recording_1.wav")));
    CHECK_FALSE (vibe::model::partialRecordingSeconds (audio.getChildFile ("recording_404.wav")).has_value());
}

namespace
{
/** T-108: every takes.json below `stateDir` (the Recovery root), as JSON. */
std::vector<json> takesFiles (const vibe::test::TempDir& stateDir)
{
    std::vector<json> result;
    for (const auto& file : stateDir.path().findChildFiles (juce::File::findFiles, true, "takes.json"))
        result.push_back (json::parse (file.loadFileAsString().toStdString()));
    return result;
}

/** T-108: the track ids takes.json lists (empty if there is none). */
std::vector<std::string> takesJsonTracks (const vibe::test::TempDir& stateDir)
{
    std::vector<std::string> ids;
    for (const auto& takes : takesFiles (stateDir))
        for (const auto& take : takes.at ("takes"))
            ids.push_back (take.at ("trackId").get<std::string>());
    return ids;
}
} // namespace

TEST_CASE ("T-108 review 5 a track armed during the take is added to takes.json, which a normal stop drops",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    vibe::test::TempDir stateDir;
    rig.dispatcher.enableAutosave (stateDir.path());
    const auto first = rig.armedTrack (json::array ({"Test In 1"}));
    const auto other =
        call (rig.dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    call (rig.dispatcher, "track.setInput", {{"trackId", other}, {"audioChannels", {"Test In 2"}}});
    call (rig.dispatcher, "track.setMonitor", {{"trackId", other}, {"monitor", "off"}});

    call (rig.dispatcher, "transport.setPosition", {{"position", 0.0}});
    REQUIRE (call (rig.dispatcher, "transport.record").at ("recording").at ("active") == true);
    REQUIRE (waitFor ([&] { return takesJsonTracks (stateDir) == std::vector<std::string>{first}; }));

    // A punch-in during the take (Tracktion's recordingAboutToStart outside its deferred record()).
    call (rig.dispatcher, "track.setArmed", {{"trackId", other}, {"armed", true}});
    REQUIRE (waitFor ([&] { return takesJsonTracks (stateDir) == std::vector<std::string>{first, other}; }));
    const auto takes = takesFiles (stateDir).at (0).at ("takes");
    for (const auto& take : takes)
    {
        const juce::File file (juce::String (take.at ("file").get<std::string>()));
        CHECK (vibe::model::isRecordingFile (file));
        CHECK (file.existsAsFile());
    }

    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("currentBeat").get<double>() >= 2.0; }));
    call (rig.dispatcher, "transport.stop");
    // The copy written right after the stop holds the take: takes.json is gone, the session's copy stays.
    CHECK (takesFiles (stateDir).empty());
    CHECK (rig.dispatcher.context().autosave().sessionId().has_value());
    CHECK (rig.clipsOf (first).size() == 1);
    CHECK (rig.clipsOf (other).size() == 1);
}

TEST_CASE ("T-108 review 5 takes.json is dropped after a device-list rebuild discards the take",
           "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    vibe::test::TempDir stateDir;
    rig.dispatcher.enableAutosave (stateDir.path());
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    recordAtLeast (rig, 1.0);
    REQUIRE (takesJsonTracks (stateDir) == std::vector<std::string>{audio});

    auto& devices = rig.host.engine().getDeviceManager();
    REQUIRE (devices.createVirtualMidiDevice ("T-108 hotplug").wasOk());
    REQUIRE (waitFor ([&] { return rig.transport().at ("recording").at ("active") == false; }));
    vibe::test::pumpMessageLoop (50);
    const auto changes = rig.dispatcher.takeEngineChanges();
    REQUIRE (changes.size() == 1);
    REQUIRE (changes[0].reason.has_value());
    CHECK (changes[0].reason->code == vibe::schema::ProjectChangeReasonCode::devicesChanged);

    // The next tick writes the copy without the take (nothing of it was kept) and drops takes.json.
    rig.dispatcher.runAutosave (Clock::now());
    CHECK (takesFiles (stateDir).empty());
    CHECK (rig.clipsOf (audio).empty());
}

TEST_CASE ("T-108 review 5 with autosave off a take writes no takes.json", "[recording][realtime][testdevices]")
{
    RecordingRig rig;
    vibe::test::TempDir stateDir;
    rig.dispatcher.enableAutosave (stateDir.path());
    call (rig.dispatcher, "settings.set", {{"autosave", {{"enabled", false}}}});
    const auto audio = rig.armedTrack (json::array ({"Test In 1"}));
    recordAtLeast (rig, 1.0);
    vibe::test::pumpMessageLoop (50);
    CHECK (takesFiles (stateDir).empty());
    CHECK_FALSE (rig.dispatcher.context().autosave().sessionId().has_value());
    call (rig.dispatcher, "transport.stop");
    rig.dispatcher.runAutosave (Clock::now());
    CHECK (takesFiles (stateDir).empty());
    CHECK (rig.clipsOf (audio).size() == 1);
}
