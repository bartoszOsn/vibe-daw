// T-132: audio warp (clip.setWarp); model in docs/decisions/T-132.md.
// AC1: a 120 BPM drum loop warped into a 90 and a 150 BPM project has its hits within 5 ms of the grid; a sine keeps
// its
//      pitch within 5 cents.
// AC2: a warped clip starts sample-aligned within 5 ms; a clip that is not stretched plays the file sample by sample
//      (the audio goldens, unchanged, cover the rest).
// AC3: warp settings undo, survive save/open, play in real time and render the same offline.
// Also: tempo changes, the other clip commands on warped clips, playback while the stretch runs, the cache of stretched
//      files, validation, peaks, version.diff.
// Review findings: the state of the stretched copy (Clip.warp.state) and its announcement, retries, renders that wait
// or
//      give up, copies kept while they play, exceptions on the worker thread. tests/rpc/test_warp.py covers quitting
//      during a render and folders left by a crash; RpcServerTests.cpp other clients' commands during a wait.
// T-133: the pitch of clips (clip.setPitch), which uses the same stretched copies. AC1: frequency within 5 cents and an
//      unchanged length; AC3: undo and save/open.
// With T-124: copies of tracks with warped clips.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/Paths.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TimeStretch.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/StretchedAudio.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <tracktion_graph/tracktion_graph.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double renderRate = 48000.0;
constexpr double sourceTempo = 120.0;
constexpr double toleranceMs = 5.0;

juce::AudioBuffer<float> readFile (const juce::File& file)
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

float largestDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    REQUIRE (a.getNumSamples() == b.getNumSamples());
    REQUIRE (a.getNumChannels() == b.getNumChannels());
    float largest = 0.0f;
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        for (int i = 0; i < a.getNumSamples(); ++i)
            largest = std::max (largest, std::abs (a.getSample (ch, i) - b.getSample (ch, i)));
    return largest;
}

/** `beats` beats of a drum loop at 120 BPM: a kick or a snare on every beat, a hi-hat on every off-beat. */
juce::AudioBuffer<float> drumLoop (int beats, double rate = renderRate, int channels = 1)
{
    const auto beatSeconds = 60.0 / sourceTempo;
    juce::AudioBuffer<float> buffer (channels, static_cast<int> (std::llround (beats * beatSeconds * rate)));
    buffer.clear();
    juce::Random random (132);
    const auto add = [&] (double seconds, int kind)
    {
        const auto start = static_cast<int> (std::llround (seconds * rate));
        const auto length = static_cast<int> (rate * (kind == 0 ? 0.2 : kind == 1 ? 0.15 : 0.04));
        double phase = 0.9;
        for (int i = 0; i < length && start + i < buffer.getNumSamples(); ++i)
        {
            const auto t = i / rate;
            const auto noise = random.nextDouble() * 2.0 - 1.0;
            double value = 0.0;
            if (kind == 0)
            {
                phase += juce::MathConstants<double>::twoPi * (50.0 + 150.0 * std::exp (-40.0 * t)) / rate;
                value = 0.8 * std::sin (phase) * std::exp (-18.0 * t);
            }
            else if (kind == 1)
                value = (0.35 * noise + 0.25 * std::sin (0.9 + 1194.0 * t)) * std::exp (-28.0 * t);
            else
                value = 0.25 * noise * std::exp (-120.0 * t);
            for (int ch = 0; ch < channels; ++ch)
                buffer.addSample (ch, start + i, static_cast<float> (value));
        }
    };
    for (int beat = 0; beat < beats; ++beat)
    {
        add (beat * beatSeconds, beat % 2);
        add ((beat + 0.5) * beatSeconds, 2);
    }
    return buffer;
}

/** Time of the hit near `seconds` (+-30 ms): the first sample step above 35 % of the largest one there. */
double hitTime (const juce::AudioBuffer<float>& buffer, double seconds, double rate = renderRate)
{
    const auto* data = buffer.getReadPointer (0);
    const auto from = std::max (1, static_cast<int> ((seconds - 0.03) * rate));
    const auto to = std::min (buffer.getNumSamples(), static_cast<int> ((seconds + 0.03) * rate));
    float largest = 0.0f;
    for (int i = from; i < to; ++i)
        largest = std::max (largest, std::abs (data[i] - data[i - 1]));
    if (largest < 0.01f)
        return -1.0; // silence
    for (int i = from; i < to; ++i)
        if (std::abs (data[i] - data[i - 1]) > 0.35f * largest)
            return i / rate;
    return -1.0;
}

/** Largest distance in ms between the hits of the drum loop starting at `startBeat` and the grid (every half beat). The
    very first hit is left out: it starts from silence, see AC2. */
double worstHitErrorMs (const juce::AudioBuffer<float>& buffer, double startBeat, double beats, double tempo)
{
    double worst = 0.0;
    for (double beat = 0.5; beat < beats; beat += 0.5)
    {
        const auto expected = (startBeat + beat) * 60.0 / tempo;
        worst = std::max (worst, std::abs (hitTime (buffer, expected) - expected) * 1000.0);
    }
    return worst;
}

/** Frequency from the zero crossings between two times. */
double frequencyOf (const juce::AudioBuffer<float>& buffer, double fromSeconds, double toSeconds)
{
    const auto* data = buffer.getReadPointer (0);
    double first = -1.0, last = -1.0;
    int periods = 0;
    for (int i = static_cast<int> (fromSeconds * renderRate); i < static_cast<int> (toSeconds * renderRate); ++i)
        if (data[i - 1] < 0.0f && data[i] >= 0.0f)
        {
            const auto crossing = i - 1 + static_cast<double> (-data[i - 1] / (data[i] - data[i - 1]));
            if (first < 0.0)
                first = crossing;
            else
                ++periods;
            last = crossing;
        }
    REQUIRE (periods > 10);
    return periods * renderRate / (last - first);
}

double cents (double frequency, double reference)
{
    return 1200.0 * std::log2 (frequency / reference);
}

/** `value` without the state of the stretched copies, which depends on time and is no property of the project. */
json withoutWarpState (json value)
{
    for (const auto* stretched : {"warp", "pitch"})
        if (value.is_object() && value.contains (stretched))
            for (const auto* name : {"state", "error"})
                value[stretched].erase (name);
    if (value.is_structured())
        for (auto& item : value)
            item = withoutWarpState (item);
    return value;
}

/** Replaces the engine's stretching: each stretch waits for release(), then writes the source file unchanged, fails or
    throws. */
struct ControlledStretch
{
    std::atomic<bool> released{false};
    std::atomic<int> calls{0};
    std::atomic<std::int64_t> bytesFree{1000000000};
    std::mutex lock;
    vibe::audio::StretchResult failure; ///< used if it has an error; guarded by lock
    std::atomic<bool> throws{false};

    void failWith (std::string error, std::int64_t bytesNeeded = 0)
    {
        const std::lock_guard guard (lock);
        failure = {};
        failure.error = std::move (error);
        failure.writeFailed = bytesNeeded > 0;
        failure.bytesNeeded = bytesNeeded;
    }

    vibe::model::StretchedAudioCache::TestHooks hooks()
    {
        return {[this] (const juce::File& source, const juce::File& destination, const vibe::audio::StretchSettings&,
                        const std::atomic<bool>& cancel, std::atomic<std::int64_t>&)
                {
                    ++calls;
                    while (!released && !cancel)
                        juce::Thread::sleep (2);
                    if (cancel)
                        return vibe::audio::StretchResult{}; // the test may be writing the source again
                    if (throws)
                        throw std::bad_alloc();
                    const std::lock_guard guard (lock);
                    auto result = failure;
                    result.ok = result.error.empty() && source.copyFileTo (destination);
                    return result;
                },
                [this] { return bytesFree.load(); }};
    }
};

/** Copies the null device's output into memory (audio thread: no allocation or locks). */
class CaptureTap final : public vibe::audio::OutputTap
{
public:
    explicit CaptureTap (int capacity)
        : samples (2, capacity)
    {
        samples.clear();
    }

    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        const auto start = written.load (std::memory_order_relaxed);
        const auto todo = std::min (numSamples, samples.getNumSamples() - start);
        if (todo <= 0)
            return;
        for (int ch = 0; ch < std::min (numChannels, samples.getNumChannels()); ++ch)
            std::memcpy (samples.getWritePointer (ch, start), channels[ch],
                         sizeof (float) * static_cast<std::size_t> (todo));
        written.store (start + todo, std::memory_order_release);
    }

    [[nodiscard]] bool isFull() const noexcept
    {
        return written.load (std::memory_order_acquire) >= samples.getNumSamples();
    }
    [[nodiscard]] const juce::AudioBuffer<float>& buffer() const noexcept { return samples; }

private:
    juce::AudioBuffer<float> samples;
    std::atomic<int> written{0};
};

/** Copies the null device's output into memory at the place in the song that the play head reports for each block.
    Not by order of arrival: Tracktion starts the play head and then posts the start position to it. If an audio block
    runs in between, that block sounds twice (about 1 of 400 starts on a busy machine). The rest of the song is on time,
    but one block late relative to the first sound. */
class SongTap final : public vibe::audio::OutputTap
{
public:
    SongTap (tracktion::graph::PlayHead& playHeadToFollow, int capacity)
        : playHead (playHeadToFollow)
        , samples (2, capacity)
    {
        samples.clear();
    }

    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        const auto position = playHead.getPosition(); // of this block: it changes when the next one starts
        if (!playHead.isPlaying() || position < 0 || full.load (std::memory_order_relaxed))
            return;
        if (position <= lastPosition)
            repeated.store (true, std::memory_order_relaxed);
        lastPosition = position;
        const auto todo = std::min<std::int64_t> (numSamples, samples.getNumSamples() - position);
        for (int ch = 0; todo > 0 && ch < std::min (numChannels, samples.getNumChannels()); ++ch)
            std::memcpy (samples.getWritePointer (ch, static_cast<int> (position)), channels[ch],
                         sizeof (float) * static_cast<std::size_t> (todo));
        if (todo < numSamples)
            full.store (true, std::memory_order_release);
    }

    [[nodiscard]] bool isFull() const noexcept { return full.load (std::memory_order_acquire); }
    /** The play head was set back: a part of the song was played twice. */
    [[nodiscard]] bool wentBack() const noexcept { return repeated.load(); }
    [[nodiscard]] const juce::AudioBuffer<float>& buffer() const noexcept { return samples; }

private:
    tracktion::graph::PlayHead& playHead;
    juce::AudioBuffer<float> samples;
    std::int64_t lastPosition = -1; ///< audio thread only
    std::atomic<bool> repeated{false}, full{false};
};

/** Records the output from the first block of playback on, while the song loops. */
class LoopTap final : public vibe::audio::OutputTap
{
public:
    LoopTap (tracktion::graph::PlayHead& playHeadToFollow, std::int64_t loopStart, std::int64_t loopLength,
             int capacity)
        : playHead (playHeadToFollow)
        , start (loopStart)
        , length (loopLength)
        , samples (2, capacity)
    {
        samples.clear();
    }

    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        if (!playHead.isPlaying() || isFull())
            return;
        const auto done = written.load (std::memory_order_relaxed);
        // In a block that reaches over the loop end the play head is set to the part after it.
        const auto expected = done % length, position = playHead.getPosition() - start;
        if (position != expected && !(position == 0 && expected + numSamples > length))
            strayed.store (true, std::memory_order_relaxed);
        const auto todo = std::min (numSamples, samples.getNumSamples() - done);
        for (int ch = 0; ch < std::min (numChannels, samples.getNumChannels()); ++ch)
            std::memcpy (samples.getWritePointer (ch, done), channels[ch],
                         sizeof (float) * static_cast<std::size_t> (todo));
        written.store (done + todo, std::memory_order_release);
    }

    [[nodiscard]] bool isFull() const noexcept
    {
        return written.load (std::memory_order_acquire) >= samples.getNumSamples();
    }
    /** A block was not where it follows from the first one: see SongTap. */
    [[nodiscard]] bool hasStrayed() const noexcept { return strayed.load(); }
    [[nodiscard]] const juce::AudioBuffer<float>& buffer() const noexcept { return samples; }

private:
    tracktion::graph::PlayHead& playHead;
    const std::int64_t start, length;
    juce::AudioBuffer<float> samples;
    std::atomic<int> written{0};
    std::atomic<bool> strayed{false};
};

struct Fixture
{
    ControlledStretch stretch; // used after controlStretching(); outlives the engine's worker threads
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;
    bool startRepeated = false; ///< by the last play(): see SongTap

    explicit Fixture (double tempo = sourceTempo, vibe::AudioDeviceMode device = vibe::AudioDeviceMode::none)
        : testEngine (device)
    {
        run ("project.new", {{"tempoBpm", tempo}});
        track = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        pumpMessageLoop (20);
        return withoutWarpState (result.value());
    }

    void controlStretching() { cache().setHooksForTests (stretch.hooks()); }

    /** Clip.warp of the project's only clip, with its state. */
    json warp() { return dispatcher.dispatch ("project.get").value().at ("tracks")[0].at ("clips")[0].at ("warp"); }

    bool waitForState (const std::string& state)
    {
        for (int i = 0; i < 500 && warp().at ("state") != state; ++i)
            pumpMessageLoop (10);
        return warp().at ("state") == state;
    }

    /** Number of announced state changes since the last call. */
    int announcedStateChanges()
    {
        int count = 0;
        for (const auto& change : dispatcher.takeEngineChanges())
        {
            CHECK (change.cause == "clip.setWarp");
            REQUIRE (change.reason.has_value());
            CHECK (change.reason->code == vibe::schema::ProjectChangeReasonCode::warpStateChanged);
            ++count;
        }
        return count;
    }

    /** Runs a command that must fail with `code` at `path` and change nothing. */
    void fails (std::string_view method, const json& params, const std::string& path,
                ErrorCode code = ErrorCode::invalidParams)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        if (!path.empty())
            CHECK (result.error().data.at ("path") == path);
        CHECK (snapshot() == before);
        CHECK (undoSteps() == steps);
    }

    std::string audioClip (double start, const juce::AudioBuffer<float>& buffer, double rate = renderRate)
    {
        const auto file = testEngine.tempDir().file ("source.wav");
        REQUIRE (vibe::test::writeWav (file, buffer, rate, 24));
        return run ("clip.importAudio",
                    {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
            .at ("clip")
            .at ("id")
            .get<std::string>();
    }

    json setWarp (const std::string& clip, double sourceBpm)
    {
        return run ("clip.setWarp", {{"clipId", clip}, {"enabled", true}, {"sourceBpm", sourceBpm}}).at ("clip");
    }

    void setTempo (double tempo) { run ("transport.setTempo", {{"tempoBpm", tempo}}); }

    json clip (const std::string& id)
    {
        const auto project = run ("project.get");
        for (const auto& t : project.at ("tracks"))
            for (const auto& c : t.at ("clips"))
                if (c.at ("id") == id)
                    return c;
        FAIL ("clip not found");
        return {};
    }

    std::string snapshot()
    {
        const auto project = run ("project.get");
        return project.at ("tempoBpm").dump() + project.at ("tracks").dump();
    }

    int undoSteps() { return project().undoManager().getUndoDescriptions().size(); }
    vibe::model::Project& project() { return *dispatcher.context().project(); }
    vibe::model::StretchedAudioCache& cache() { return *vibe::stretchedAudioCache (testEngine.engine()); }

    /** Runs the command as one undo step and checks that undo and redo restore the project exactly. */
    json undoable (std::string_view method, const json& params)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        auto result = run (method, params);
        const auto after = snapshot();
        INFO (std::string (method) << " " << params.dump());
        CHECK (after != before);
        CHECK (undoSteps() == steps + 1);
        run ("edit.undo");
        CHECK (snapshot() == before);
        run ("edit.redo");
        CHECK (snapshot() == after);
        return result;
    }

    /** Offline render (48 kHz, 32-bit float) of the first `beats` beats. */
    juce::AudioBuffer<float> render (double beats)
    {
        const auto seconds = beats * 60.0 / run ("transport.get").at ("tempoBpm").get<double>();
        vibe::RenderOptions options;
        options.sampleRate = renderRate;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            project(), {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds)}, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        return readFile (file);
    }

    void waitForStretching()
    {
        for (int i = 0; i < 3000 && project().warpedAudio()->isStretching(); ++i)
            pumpMessageLoop (10);
        REQUIRE_FALSE (project().warpedAudio()->isStretching());
    }

    /** Plays the first `seconds` of the song and returns the output, sample 0 = the start of the song. `duringPlayback`
        runs once, about half a second after the start. */
    juce::AudioBuffer<float> play (double seconds, const std::function<void()>& duringPlayback = {})
    {
        auto* device = testEngine.engineHost().nullAudioDevice();
        REQUIRE (device != nullptr);
        auto& transport = project().edit().getTransport();
        transport.ensureContextAllocated();
        auto* playHead = transport.getCurrentPlaybackContext()->getNodePlayHead();
        REQUIRE (playHead != nullptr);
        SongTap tap (*playHead, static_cast<int> (seconds * renderRate));
        device->setOutputTap (&tap);
        run ("transport.play");
        if (duringPlayback)
        {
            pumpMessageLoop (500);
            duringPlayback();
        }
        for (int i = 0; i < 1000 && !tap.isFull(); ++i)
            pumpMessageLoop (10);
        device->setOutputTap (nullptr);
        CHECK (project().playback().restartCount() == 0);
        run ("transport.stop");
        REQUIRE (tap.isFull());
        startRepeated = tap.wentBack();
        return tap.buffer();
    }

    /** Plays the transport loop [startBeat, startBeat + lengthBeats) `passes` times and returns the output; nothing if
        playback did not start in one go (see SongTap). */
    std::optional<juce::AudioBuffer<float>> playTransportLoop (double startBeat, double lengthBeats, int passes)
    {
        const auto samplesPerBeat = 60.0 / run ("transport.get").at ("tempoBpm").get<double>() * renderRate;
        run ("transport.setLoop", {{"enabled", true}, {"start", startBeat}, {"length", lengthBeats}});
        run ("transport.setPosition", {{"position", startBeat}});
        pumpMessageLoop (300);

        auto* device = testEngine.engineHost().nullAudioDevice();
        REQUIRE (device != nullptr);
        auto& transport = project().edit().getTransport();
        transport.ensureContextAllocated();
        auto* playHead = transport.getCurrentPlaybackContext()->getNodePlayHead();
        REQUIRE (playHead != nullptr);
        const auto pass = std::llround (lengthBeats * samplesPerBeat);
        LoopTap tap (*playHead, std::llround (startBeat * samplesPerBeat), pass, static_cast<int> (passes * pass));
        device->setOutputTap (&tap);
        run ("transport.play");
        for (int i = 0; i < 1000 && !tap.isFull(); ++i)
            pumpMessageLoop (10);
        device->setOutputTap (nullptr);
        run ("transport.stop");
        REQUIRE (tap.isFull());
        if (tap.hasStrayed())
            return std::nullopt;
        return tap.buffer();
    }

    static int firstSound (const juce::AudioBuffer<float>& buffer)
    {
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            if (std::abs (buffer.getSample (0, i)) > 0.001f)
                return i;
        FAIL ("silence");
        return 0;
    }
};
} // namespace

TEST_CASE ("T-132 AC1 a warped 120 BPM drum loop has its hits on the grid at 90 and 150 BPM", "[clip-warp]")
{
    const auto tempo = GENERATE (90.0, 150.0);
    const auto [rate, channels] = GENERATE (std::pair{48000.0, 1}, std::pair{44100.0, 2});
    CAPTURE (tempo, rate, channels);

    SECTION ("imported into a project at that tempo")
    {
        Fixture f (tempo);
        const auto id = f.audioClip (4, drumLoop (16, rate, channels), rate);
        CHECK (f.clip (id).at ("length").get<double>() == Approx (8.0 * tempo / 60.0));
        const auto clip = f.setWarp (id, sourceTempo);
        CHECK (clip.at ("start") == 4.0);
        CHECK (clip.at ("length").get<double>() == Approx (16.0).margin (1.0e-6));
        CHECK (clip.at ("warp") == json{{"sourceBpm", 120.0}});
        const auto worst = worstHitErrorMs (f.render (20), 4, 16, tempo);
        CAPTURE (worst);
        CHECK (worst < toleranceMs);
    }
    SECTION ("warped at 120 BPM, then the project tempo changes")
    {
        Fixture f;
        const auto id = f.audioClip (4, drumLoop (16, rate, channels), rate);
        const auto before = f.run ("clip.setWarp", {{"clipId", id}, {"enabled", true}}).at ("clip");
        CHECK (before.at ("warp") == json{{"sourceBpm", 120.0}}); // the project tempo
        f.undoable ("transport.setTempo", {{"tempoBpm", tempo}});
        CHECK (f.clip (id) == before);
        const auto worst = worstHitErrorMs (f.render (20), 4, 16, tempo);
        CAPTURE (worst);
        CHECK (worst < toleranceMs);
    }
}

TEST_CASE ("T-132 AC1 a warped sine keeps its pitch and level", "[clip-warp]")
{
    const auto tempo = GENERATE (90.0, 150.0);
    const auto frequency = GENERATE (55.0, 440.0, 3000.0);
    CAPTURE (tempo, frequency);
    Fixture f (tempo);
    const auto id = f.audioClip (0, vibe::test::sineBuffer (4.0, frequency, renderRate, 1));
    f.setWarp (id, sourceTempo);
    const auto rendered = f.render (8);
    const auto seconds = 8.0 * 60.0 / tempo;
    const auto error = cents (frequencyOf (rendered, 0.5, seconds - 0.5), frequency);
    CAPTURE (error);
    CHECK (std::abs (error) < 5.0);
    const auto middle = static_cast<int> (renderRate);
    CHECK (rendered.getRMSLevel (0, middle, middle) == Approx (0.5 / std::sqrt (2.0)).epsilon (0.03));
}

TEST_CASE ("T-132 AC2 a warped clip starts on time, also in the middle of its file", "[clip-warp]")
{
    const auto tempo = GENERATE (90.0, 150.0);
    const auto trimmedBeats = GENERATE (0.0, 3.0); // the clip starts at a hit of the file
    CAPTURE (tempo, trimmedBeats);
    Fixture f (tempo);
    const auto id = f.audioClip (2, drumLoop (8));
    f.setWarp (id, sourceTempo);
    if (trimmedBeats > 0.0)
        f.run ("clip.setOffset", {{"clipId", id}, {"offset", trimmedBeats}});
    const auto rendered = f.render (8);

    const auto start = 2.0 * 60.0 / tempo;
    const auto startSample = static_cast<int> (std::floor (start * renderRate));
    CHECK (juce::exactlyEqual (rendered.getMagnitude (0, startSample), 0.0f)); // nothing before the clip
    const auto hit = hitTime (rendered, start);
    CAPTURE (hit - start);
    CHECK (hit >= 0.0);
    CHECK (std::abs (hit - start) * 1000.0 < toleranceMs);
}

TEST_CASE ("T-132 AC2 a clip that needs no stretching plays its file sample by sample", "[clip-warp]")
{
    Fixture f;
    const auto id = f.audioClip (1, drumLoop (8));
    const auto plain = f.render (10);

    const auto clip = f.setWarp (id, sourceTempo);
    CHECK (clip.at ("length") == 8.0);
    CHECK (juce::exactlyEqual (largestDifference (f.render (10), plain), 0.0f));

    f.setTempo (90);
    f.setTempo (sourceTempo);
    CHECK (juce::exactlyEqual (largestDifference (f.render (10), plain), 0.0f));

    f.setTempo (90);
    f.run ("clip.setWarp", {{"clipId", id}, {"enabled", false}});
    f.setTempo (sourceTempo);
    CHECK (largestDifference (f.render (10), plain) < 1.0e-6f);
}

TEST_CASE ("T-132 AC3 warp undoes exactly and survives save and open", "[clip-warp][project-file]")
{
    Fixture f (90);
    const auto id = f.audioClip (0, drumLoop (8));
    f.run ("clip.setFades", {{"clipId", id}, {"fadeIn", 0.25}, {"fadeOut", 0.5}});
    const auto natural = f.clip (id);

    auto clip = f.undoable ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 120}}).at ("clip");
    CHECK (clip.at ("length") == 8.0);
    CHECK (clip.at ("fadeIn") == 0.25);
    CHECK (clip.at ("fadeOut") == 0.5);
    clip = f.undoable ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 60}}).at ("clip");
    CHECK (clip.at ("length") == 4.0);
    f.undoable ("clip.setWarp", {{"clipId", id}, {"enabled", false}});
    CHECK (f.clip (id) == natural);
    f.run ("edit.undo");
    f.run ("edit.undo");

    const auto before = f.clip (id);
    const auto rendered = f.render (9);
    const auto stretches = f.cache().completedCount();
    const auto folder = f.testEngine.tempDir().file ("warp.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.new");
    f.run ("project.open", {{"path", folder}});
    CHECK (f.clip (id) == before);
    CHECK_FALSE (f.run ("project.get").at ("dirty").get<bool>());
    CHECK (juce::exactlyEqual (largestDifference (f.render (9), rendered), 0.0f));
    CHECK (f.cache().completedCount() == stretches); // the stored file has the same content: nothing to stretch again
}

TEST_CASE ("T-132 AC3 a warped clip plays in real time what it renders offline", "[clip-warp][playback]")
{
    const auto tempo = GENERATE (90.0, 150.0);
    CAPTURE (tempo);
    constexpr double seconds = 2.0;
    juce::AudioBuffer<float> played, rendered;
    // Tracktion plays the first block after a repeated start (see SongTap) slightly differently, and a second play()
    // likewise. This test compares sample by sample, so it then starts again with a new project.
    bool startRepeated = true;
    for (int attempt = 0; attempt < 5 && startRepeated; ++attempt)
    {
        Fixture f (tempo, vibe::AudioDeviceMode::nullRealtime);
        const auto id = f.audioClip (0, drumLoop (8));
        f.setWarp (id, sourceTempo);
        f.waitForStretching();
        pumpMessageLoop (300); // let Tracktion settle its device and playback graph
        played = f.play (seconds);
        rendered = f.render (8);
        startRepeated = f.startRepeated;
    }
    REQUIRE_FALSE (startRepeated);
    CHECK (Fixture::firstSound (rendered) < static_cast<int> (renderRate * toleranceMs / 1000.0));
    juce::AudioBuffer<float> expected (2, played.getNumSamples());
    for (int ch = 0; ch < 2; ++ch)
        expected.copyFrom (ch, 0, rendered, ch, 0, expected.getNumSamples());
    CHECK (largestDifference (played, expected) < 1.0e-4f);
}

TEST_CASE ("T-132 a clip plays in time while its audio is still being stretched", "[clip-warp][playback]")
{
    // 4 minutes: stretching takes much longer than this test plays.
    Fixture f (90, vibe::AudioDeviceMode::nullRealtime);
    const auto id = f.audioClip (0, drumLoop (480));
    pumpMessageLoop (300);
    f.setWarp (id, sourceTempo);
    bool looped = GENERATE (false, true);
    CAPTURE (looped);
    if (looped)
    {
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 2}, {"loopLength", 2}});
        f.run ("clip.setStart", {{"clipId", id}, {"start", 2}});
        f.run ("clip.move", {{"clipId", id}, {"start", 0}});
    }
    const auto played = f.play (5.0);
    REQUIRE (f.project().warpedAudio()->isStretching());
    CHECK (Fixture::firstSound (played) < static_cast<int> (renderRate * toleranceMs / 1000.0));
    const auto worst = worstHitErrorMs (played, 0, 7, 90);
    CAPTURE (worst);
    CHECK (worst < toleranceMs);

    // Deleting the clip stops the work.
    f.run ("clip.delete", {{"clipId", id}});
    CHECK_FALSE (f.project().warpedAudio()->isStretching());
    CHECK (f.cache().readyCount() == 0);
}

TEST_CASE ("T-132 a tempo change during playback keeps a warped clip playing in time", "[clip-warp][playback]")
{
    Fixture f (sourceTempo, vibe::AudioDeviceMode::nullRealtime);
    const auto id = f.audioClip (0, drumLoop (32));
    f.setWarp (id, sourceTempo);
    pumpMessageLoop (300);
    f.run ("transport.play");
    pumpMessageLoop (500);
    f.setTempo (90);
    f.waitForStretching();
    pumpMessageLoop (200);

    // The stretched copy is what plays now: compare with the offline render at any alignment within a beat.
    CaptureTap tap (static_cast<int> (3.0 * renderRate));
    auto* device = f.testEngine.engineHost().nullAudioDevice();
    device->setOutputTap (&tap);
    for (int i = 0; i < 1000 && !tap.isFull(); ++i)
        pumpMessageLoop (10);
    device->setOutputTap (nullptr);
    CHECK (f.project().playback().restartCount() == 0);
    f.run ("transport.stop");
    REQUIRE (tap.isFull());

    const auto rendered = f.render (32);
    const auto length = static_cast<int> (2.0 * renderRate);
    const auto* wanted = tap.buffer().getReadPointer (0);
    const auto* data = rendered.getReadPointer (0);
    // A sample-exact copy of the captured 2 s must exist in the render.
    int loudest = 0;
    for (int i = 0; i < length; ++i)
        if (std::abs (wanted[i]) > std::abs (wanted[loudest]))
            loudest = i;
    bool found = false;
    for (int shift = 0; shift + length < rendered.getNumSamples() && !found; ++shift)
    {
        if (std::abs (data[shift + loudest] - wanted[loudest]) > 1.0e-4f)
            continue;
        found = true;
        for (int i = 0; i < length && found; ++i)
            found = std::abs (data[shift + i] - wanted[i]) <= 1.0e-4f;
    }
    CHECK (found);
}

TEST_CASE ("T-132 a warped clip keeps its place, offset, loop and fades in beats when the tempo changes",
           "[clip-warp][tempo]")
{
    const bool looped = GENERATE (false, true);
    CAPTURE (looped);
    Fixture f (100);
    const auto id = f.audioClip (4, drumLoop (8));
    f.setWarp (id, sourceTempo);
    f.run ("clip.setOffset", {{"clipId", id}, {"offset", 1.5}});
    f.run ("clip.setFades", {{"clipId", id}, {"fadeIn", 0.5}, {"fadeOut", 0.25}});
    if (looped)
    {
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 1}, {"loopLength", 3}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 13}});
        CHECK (f.clip (id).at ("loop") == json{{"start", 1.0}, {"length", 3.0}, {"offset", 0.5}});
    }
    const auto before = f.clip (id);
    for (const double tempo : {187.0, 60.0, 120.01, 120.0, 999.0, 20.0})
    {
        CAPTURE (tempo);
        f.undoable ("transport.setTempo", {{"tempoBpm", tempo}});
        CHECK (f.clip (id) == before);
    }
    for (int i = 0; i < 6; ++i)
        f.run ("edit.undo");
    CHECK (f.clip (id) == before);
}

TEST_CASE ("T-132 the other clip commands treat a warped clip like any audio clip", "[clip-warp]")
{
    Fixture f (90);
    const auto id = f.audioClip (0, drumLoop (8));
    f.setWarp (id, sourceTempo);
    const auto whole = f.render (17);

    SECTION ("split and trimmed parts play on without a gap")
    {
        const auto second = f.undoable ("clip.split", {{"clipId", id}, {"beat", 3.3}}).at ("second");
        CHECK (second.at ("offset") == 3.3);
        CHECK (second.at ("warp") == json{{"sourceBpm", 120.0}});
        CHECK (largestDifference (f.render (17), whole) < 1.0e-4f);
        f.run ("edit.undo");
        f.undoable ("clip.setStart", {{"clipId", id}, {"start", 2}});
        CHECK (f.clip (id).at ("offset") == 2.0);
        f.undoable ("clip.setStart", {{"clipId", id}, {"start", 0}});
        CHECK (largestDifference (f.render (17), whole) < 1.0e-4f);
    }
    SECTION ("a loop repeats like copies")
    {
        f.run ("clip.duplicate", {{"clipId", id}});
        const auto copies = f.render (17);
        f.run ("edit.undo");
        f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", true}});
        f.undoable ("clip.resize", {{"clipId", id}, {"length", 16}});
        CHECK (largestDifference (f.render (17), copies) < 1.0e-4f);
        const auto off = f.undoable ("clip.setLoop", {{"clipId", id}, {"enabled", false}}).at ("clip");
        CHECK (off.at ("length") == 8.0);
    }
    SECTION ("the file ends where the stretched file ends")
    {
        f.fails ("clip.resize", {{"clipId", id}, {"length", 8.1}}, "params.length");
        f.fails ("clip.setOffset", {{"clipId", id}, {"offset", 8}}, "params.offset");
        CHECK (f.undoable ("clip.setOffset", {{"clipId", id}, {"offset", 5}}).at ("clip").at ("length") == 3.0);
        f.undoable ("clip.move", {{"clipId", id}, {"start", 9}});
        CHECK (worstHitErrorMs (f.render (13), 9, 3, 90) < toleranceMs);
    }
    SECTION ("a looped clip keeps its length and loops the same part of the file when the warp changes")
    {
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 2}, {"loopLength", 4}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 12}});
        auto clip = f.undoable ("clip.setWarp", {{"clipId", id}, {"enabled", false}}).at ("clip");
        CHECK (clip.at ("length") == 12.0);
        CHECK (clip.at ("loop") == json{{"start", 1.5}, {"length", 3.0}, {"offset", 1.5}}); // natural speed at 90 BPM
        clip = f.setWarp (id, 240);
        CHECK (clip.at ("length") == 12.0);
        CHECK (clip.at ("loop") == json{{"start", 4.0}, {"length", 8.0}, {"offset", 4.0}});
        f.run ("edit.undo");
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopLength", 0.0625}});
        f.run ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 120}});
        f.fails ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 60}}, "params.sourceBpm");
    }
}

TEST_CASE ("T-132 clip.setWarp validation and no-ops", "[clip-warp]")
{
    Fixture f (90);
    const auto id = f.audioClip (0, drumLoop (8)); // 6 beats
    const auto next = f.audioClip (7, drumLoop (4));
    const auto midiTrack = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    const auto midi = f.run ("clip.createMidi", {{"trackId", midiTrack}, {"start", 0}, {"length", 4}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();

    f.fails ("clip.setWarp", {{"clipId", "nope"}, {"enabled", true}}, "", ErrorCode::clipNotFound);
    f.fails ("clip.setWarp", {{"clipId", midi}, {"enabled", true}}, "params.clipId");
    f.fails ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 19}}, "");
    f.fails ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 1000}}, "");
    f.fails ("clip.setWarp", {{"clipId", id}, {"enabled", false}, {"sourceBpm", 120}}, "params.sourceBpm");
    f.fails ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 120}}, "", ErrorCode::clipOverlap);

    auto steps = f.undoSteps();
    f.run ("clip.setWarp", {{"clipId", id}, {"enabled", false}});
    CHECK (f.undoSteps() == steps);
    f.run ("clip.delete", {{"clipId", next}});
    f.setWarp (id, 120);
    steps = f.undoSteps();
    f.setWarp (id, 120);
    f.run ("clip.setWarp", {{"clipId", id}, {"enabled", true}}); // keeps 120, not the project's 90
    CHECK (f.undoSteps() == steps);
    CHECK (f.clip (id).at ("warp") == json{{"sourceBpm", 120.0}});
}

TEST_CASE ("T-132 clip.getPeaks of a warped clip shows the hits on the grid", "[clip-warp][peaks]")
{
    Fixture f (90);
    const auto id = f.audioClip (0, drumLoop (8));
    f.setWarp (id, sourceTempo);
    const auto peaks = f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 16}});
    CHECK (peaks.at ("points") == 128);
    const auto& maxima = peaks.at ("channels")[0].at ("max");
    for (int beat = 0; beat < 8; ++beat)
    {
        CAPTURE (beat);
        CHECK (maxima[static_cast<std::size_t> (beat * 16)].get<double>() > 0.2);
        if (beat > 0)
            CHECK (maxima[static_cast<std::size_t> (beat * 16 - 2)].get<double>() < 0.05);
    }
}

TEST_CASE ("T-219 AC2 the loop peaks of a warped clip show the hits on the grid", "[clip-warp][peaks][clip-loop]")
{
    Fixture f (90);
    const auto id = f.audioClip (0, drumLoop (8));
    f.setWarp (id, sourceTempo);
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 1.5}, {"loopLength", 2}});
    const auto peaks = f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 16}, {"loopOnly", true}});
    CHECK (peaks.at ("points") == 32);
    const auto& maxima = peaks.at ("channels")[0].at ("max");
    for (const std::size_t hit : {8u, 24u}) // the hits on file beats 2 and 3
    {
        CAPTURE (hit);
        CHECK (maxima[hit].get<double>() > 0.2);
        CHECK (maxima[hit - 2].get<double>() < 0.05);
    }
}

TEST_CASE ("T-120 AC1 splitting a looped warped clip leaves the render unchanged", "[clip-warp][clip-loop][split]")
{
    const auto tempo = GENERATE (90.0, 133.0);
    CAPTURE (tempo);
    Fixture f (tempo);
    const auto id = f.audioClip (0, drumLoop (8));
    f.setWarp (id, sourceTempo);
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 1}, {"loopLength", 3}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 20}});
    const auto whole = f.render (21);
    REQUIRE (whole.getMagnitude (0, whole.getNumSamples()) > 0.1f);
    const auto offset = f.clip (id).at ("loop").at ("offset").get<double>();

    for (const auto beat : {9.0 - offset, 10.3, 13.77})
    {
        CAPTURE (beat);
        const auto second = f.undoable ("clip.split", {{"clipId", id}, {"beat", beat}}).at ("second");
        CHECK (second.at ("warp") == json{{"sourceBpm", sourceTempo}});
        CHECK (second.at ("loop").at ("length") == 3.0);
        CHECK (largestDifference (whole, f.render (21)) < 1.0e-4f);
        f.run ("edit.undo");
    }

    // Splits and tempo changes together: both parts keep their place in the loop.
    const auto second = f.run ("clip.split", {{"clipId", id}, {"beat", 10.3}}).at ("second");
    f.setTempo (101);
    CHECK (f.clip (second.at ("id")).at ("loop") == second.at ("loop"));
    f.setTempo (tempo);
    CHECK (f.clip (second.at ("id")) == second);
}

TEST_CASE ("T-120 AC2 the peaks of a looped warped clip show the hits of every repeat", "[clip-warp][peaks][clip-loop]")
{
    Fixture f (90.0);
    const auto id = f.audioClip (0, drumLoop (8));
    f.setWarp (id, sourceTempo);
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 0}, {"loopLength", 2}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 6}});
    const auto pass = f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 16}, {"loopOnly", true}});
    const auto all = f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 16}});
    REQUIRE (all.at ("points") == 96);
    for (std::size_t i = 0; i < 96; ++i)
        CHECK (all.at ("channels")[0].at ("max")[i] == pass.at ("channels")[0].at ("max")[i % 32]);
}

// Here because of the fixture, which plays in real time.
TEST_CASE ("T-120 a looped MIDI clip plays in real time what it renders offline", "[clip-loop][playback]")
{
    // Switching the loop on or off during playback gives the clip another kind of node; the note that sounds must go
    // on.
    const std::string change = GENERATE ("none", "loop on", "loop off");
    CAPTURE (change);
    constexpr double seconds = 2.0;
    juce::AudioBuffer<float> played, rendered;
    bool startRepeated = true; // see "T-132 AC3 a warped clip plays in real time what it renders offline"
    for (int attempt = 0; attempt < 5 && startRepeated; ++attempt)
    {
        Fixture f (240.0, vibe::AudioDeviceMode::nullRealtime);
        const auto track = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
        f.run ("device.addInstrument", {{"trackId", track}});
        const auto length = change == "none" ? 1.5 : 12.0;
        const auto id = f.run ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", length}})
                            .at ("clip")
                            .at ("id")
                            .get<std::string>();
        const auto noteLength = change == "none" ? 0.7 : 12.0;
        f.run (
            "notes.add",
            {{"clipId", id},
             {"notes", json::array ({{{"pitch", 60}, {"start", 0.25}, {"length", noteLength}, {"velocity", 100}}})}});
        if (change != "loop on")
            f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}});
        if (change == "none")
            f.run ("clip.resize", {{"clipId", id}, {"length", 12}});
        rendered = f.render (8);
        pumpMessageLoop (300);
        std::function<void()> switchLoop;
        if (change != "none")
            switchLoop = [&] { f.run ("clip.setLoop", {{"clipId", id}, {"enabled", change == "loop on"}}); };
        played = f.play (seconds, switchLoop);
        startRepeated = f.startRepeated;
    }
    REQUIRE_FALSE (startRepeated);
    CHECK (rendered.getMagnitude (0, rendered.getNumSamples()) > 0.05f);
    juce::AudioBuffer<float> expected (2, played.getNumSamples());
    for (int ch = 0; ch < 2; ++ch)
        expected.copyFrom (ch, 0, rendered, ch, 0, expected.getNumSamples());
    CHECK (largestDifference (played, expected) < 1.0e-3f);
}

TEST_CASE ("T-120 a transport loop that starts on a note of a later repeat plays it once per pass",
           "[clip-loop][playback]")
{
    // The transport loop begins at beat 5.25: the note at 1.25 in the second repeat.
    const auto tempo = GENERATE (90.0, 125.0, 133.0);
    CAPTURE (tempo);
    constexpr double loopStart = 5.25, loopLength = 1.5;
    constexpr int passes = 3;

    const auto play = [&] (bool writtenOut)
    {
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            Fixture f (tempo, vibe::AudioDeviceMode::nullRealtime);
            const auto track = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
            f.run ("device.addInstrument", {{"trackId", track}});
            const auto id =
                f.run ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", writtenOut ? 12 : 4}})
                    .at ("clip")
                    .at ("id");
            auto notes = json::array();
            for (int repeat = 0; repeat < (writtenOut ? 3 : 1); ++repeat)
                for (const auto start : {0.0, 1.25, 2.0, 2.5})
                    notes.push_back (
                        {{"pitch", 60}, {"start", 4 * repeat + start}, {"length", 0.4}, {"velocity", 100}});
            f.run ("notes.add", {{"clipId", id}, {"notes", notes}});
            if (!writtenOut)
            {
                f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}});
                f.run ("clip.resize", {{"clipId", id}, {"length", 12}});
            }
            if (auto played = f.playTransportLoop (loopStart, loopLength, passes))
                return *std::move (played);
        }
        FAIL ("playback never started in one go");
        return juce::AudioBuffer<float>();
    };
    const auto looped = play (false), written = play (true);
    CHECK (written.getMagnitude (0, written.getNumSamples()) > 0.05f);
    CHECK (largestDifference (looped, written) < 1.0e-3f);
}

// Tracktion's MidiNode loses the note-off here, and the first note sounds on through the next passes.
TEST_CASE ("T-120 a note that ends in the last sample of the transport loop, after another one starts, does not hang",
           "[clip-loop][playback]")
{
    // Of the last sample: where the second note starts (held back, as it would be cut at once) and the first one ends.
    const auto noteOff = GENERATE (0.2, 0.5);
    CAPTURE (noteOff);
    constexpr double samplesPerBeat = 24000.0, loopEnd = 2.0;          // 120 BPM
    constexpr double noteOn = 0.8, noteOffNudge = 0.0001 * renderRate; // note-offs are 0.1 ms early
    std::optional<juce::AudioBuffer<float>> played;
    for (int attempt = 0; attempt < 5 && !played; ++attempt)
    {
        Fixture f (120.0, vibe::AudioDeviceMode::nullRealtime);
        const auto track = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
        f.run ("device.addInstrument", {{"trackId", track}});
        const auto id = f.run ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 4}})
                            .at ("clip")
                            .at ("id")
                            .get<std::string>();
        const auto firstEnd = loopEnd + (noteOffNudge - noteOff) / samplesPerBeat;
        f.run (
            "notes.add",
            {{"clipId", id},
             {"notes",
              json::array (
                  {{{"pitch", 60}, {"start", 1.5}, {"length", firstEnd - 1.5}, {"velocity", 100}},
                   {{"pitch", 67}, {"start", loopEnd - noteOn / samplesPerBeat}, {"length", 1}, {"velocity", 100}}})}});
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 8}});
        played = f.playTransportLoop (0, loopEnd, 3);
    }
    REQUIRE (played);
    for (const int pass : {0, 1, 2})
    {
        CAPTURE (pass);
        const auto beat = [&] (double value) { return static_cast<int> ((loopEnd * pass + value) * samplesPerBeat); };
        CHECK (played->getMagnitude (beat (1.0), beat (0.4) - beat (0.0)) < 1.0e-4f); // before the first note
        CHECK (played->getMagnitude (beat (1.6), beat (0.3) - beat (0.0)) > 0.05f);
    }
}

TEST_CASE ("T-120 a cut before the play head ends the held note", "[clip-loop][split][playback]")
{
    const bool trim = GENERATE (false, true);
    CAPTURE (trim);
    juce::AudioBuffer<float> played;
    bool startRepeated = true; // see "T-132 AC3 a warped clip plays in real time what it renders offline"
    for (int attempt = 0; attempt < 5 && startRepeated; ++attempt)
    {
        // The note sounds from beat 0.25 to 7.5 of an 8-beat loop. At about beat 1 the clip is cut at beat 0.5.
        Fixture f (120.0, vibe::AudioDeviceMode::nullRealtime);
        const auto track = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
        f.run ("device.addInstrument", {{"trackId", track}});
        const auto id = f.run ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 8}})
                            .at ("clip")
                            .at ("id")
                            .get<std::string>();
        f.run ("notes.add",
               {{"clipId", id},
                {"notes", json::array ({{{"pitch", 60}, {"start", 0.25}, {"length", 7.25}, {"velocity", 100}}})}});
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}});
        f.run ("clip.resize", {{"clipId", id}, {"length", 16}});
        pumpMessageLoop (300);
        played = f.play (4.5,
                         [&]
                         {
                             if (trim)
                                 f.run ("clip.setStart", {{"clipId", id}, {"start", 0.5}});
                             else
                                 f.run ("clip.split", {{"clipId", id}, {"beat", 0.5}});
                         });
        startRepeated = f.startRepeated;
    }
    REQUIRE_FALSE (startRepeated);
    const auto level = [&] (double from, double to)
    { return played.getMagnitude (static_cast<int> (from * renderRate), static_cast<int> ((to - from) * renderRate)); };
    CHECK (level (0.15, 0.4) > 0.05f);
    CHECK (level (2.5, 4.1) < 1.0e-4f);
    CHECK (level (4.15, 4.4) > 0.05f); // the next repeat
}

TEST_CASE ("T-132 version.diff lists a changed warp", "[clip-warp][versions][diff]")
{
    Fixture f;
    const auto id = f.audioClip (0, drumLoop (4));
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("diff.vibe").getFullPathName().toStdString()}});
    f.run ("version.save", {{"name", "before"}});
    f.setWarp (id, sourceTempo);
    const auto changes = f.run ("version.diff", {{"from", "v1"}, {"to", "current"}}).at ("changes");
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].at ("kind") == "clipChanged");
    CHECK (changes[0].at ("property") == "warp");
    CHECK (changes[0].at ("fromText") == "off");
    CHECK (changes[0].at ("toText") == "on (source tempo 120 BPM)");
}

TEST_CASE ("T-132 version.diff lists a changed warp in a group", "[clip-warp][versions][diff][groups]")
{
    Fixture f;
    const auto id = f.audioClip (0, drumLoop (4));
    const auto group = f.run ("track.group", {{"trackIds", {f.track}}}).at ("group").at ("id");
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("diff.vibe").getFullPathName().toStdString()}});
    f.run ("version.save", {{"name", "before"}});
    f.setWarp (id, sourceTempo);
    f.run ("track.ungroup", {{"trackId", group}});
    const auto changes = f.run ("version.diff", {{"from", "v1"}, {"to", "current"}}).at ("changes");
    INFO (changes.dump (2));
    std::vector<std::string> kinds;
    for (const auto& change : changes)
    {
        kinds.push_back (change.at ("kind"));
        if (kinds.back() == "clipChanged")
            CHECK (change.at ("property") == "warp");
    }
    std::sort (kinds.begin(), kinds.end());
    CHECK (kinds == std::vector<std::string>{"clipChanged", "trackRegrouped", "trackRemoved"});
}

TEST_CASE ("T-132 deleting a group ends the stretching of the clips in it, undo starts it again",
           "[clip-warp][state][groups]")
{
    Fixture f (90);
    f.controlStretching();
    f.setWarp (f.audioClip (0, drumLoop (4)), sourceTempo);
    const auto inner = f.run ("track.group", {{"trackIds", {f.track}}}).at ("group").at ("id").get<std::string>();
    const auto outer = f.run ("track.group", {{"trackIds", {inner}}}).at ("group").at ("id").get<std::string>();
    auto* warped = f.project().warpedAudio();
    REQUIRE (warped != nullptr);
    CHECK (warped->isStretching());

    const auto before = f.snapshot();
    f.run ("track.delete", {{"trackId", outer}});
    CHECK_FALSE (warped->isStretching());
    CHECK_FALSE (warped->lacksCopies());
    CHECK_FALSE (f.dispatcher.shouldWaitForStretching ("project.render", {{"path", "x.wav"}}, true));

    f.run ("edit.undo");
    CHECK (f.snapshot() == before);
    CHECK (warped->isStretching());
    f.stretch.released = true;
    for (int i = 0; i < 500 && warped->lacksCopies(); ++i)
        pumpMessageLoop (10);
    CHECK_FALSE (warped->lacksCopies());
}

TEST_CASE ("T-132 a duplicated track has the same warped clips and shares their stretched audio (T-124)",
           "[clip-warp][state][tracks][duplicate][groups]")
{
    const auto nested = GENERATE (false, true);
    CAPTURE (nested);
    Fixture f (90);
    // The real stretching, but only once it is released.
    auto hooks = f.stretch.hooks();
    hooks.stretch = [&control = f.stretch] (const juce::File& source, const juce::File& destination,
                                            const vibe::audio::StretchSettings& settings,
                                            const std::atomic<bool>& cancel, std::atomic<std::int64_t>& samplesDone)
    {
        ++control.calls;
        while (!control.released && !cancel)
            juce::Thread::sleep (2);
        return vibe::audio::stretchAudioFile (source, destination, settings, cancel, samplesDone);
    };
    f.cache().setHooksForTests (hooks);

    // Two clips with different source tempos, so two stretched files; the first clip also has a loop and a fade.
    const auto first = f.audioClip (0, drumLoop (8));
    f.setWarp (first, sourceTempo);
    const auto second =
        f.run ("clip.split", {{"clipId", first}, {"beat", 4}}).at ("second").at ("id").get<std::string>();
    f.setWarp (second, 100);
    f.run ("clip.setLoop", {{"clipId", first}, {"enabled", true}, {"loopStart", 1}, {"loopLength", 1.5}});
    f.run ("clip.setFades", {{"clipId", first}, {"fadeIn", 0.25}, {"fadeOut", 0.5}});
    auto original = f.track;
    if (nested)
        for (int i = 0; i < 2; ++i)
            original = f.run ("track.group", {{"trackIds", {original}}}).at ("group").at ("id").get<std::string>();

    /** The clips of a track without the ids of clip and track, with the state of their stretched audio. */
    const auto clipsOf = [&f] (const std::string& trackId)
    {
        const auto project = f.dispatcher.dispatch ("project.get").value();
        for (const auto& track : project.at ("tracks"))
            if (track.at ("id") == trackId)
            {
                auto clips = track.at ("clips");
                for (auto& clip : clips)
                    for (const auto* id : {"id", "trackId"})
                        clip.erase (id);
                return clips;
            }
        FAIL ("track not found");
        return json();
    };
    const auto checkStates = [&] (const std::string& trackId, const std::string& state)
    {
        const auto clips = clipsOf (trackId);
        REQUIRE (clips.size() == 2);
        CHECK (clips[0].at ("warp") == json{{"sourceBpm", 120.0}, {"state", state}});
        CHECK (clips[1].at ("warp") == json{{"sourceBpm", 100.0}, {"state", state}});
    };

    // Duplicated while the audio is being stretched: the copy waits for the same files.
    const auto copies = f.run ("track.duplicate", {{"trackIds", {original}}}).at ("tracks");
    REQUIRE (copies.size() == (nested ? 3u : 1u));
    const auto copy = copies.front().at ("id").get<std::string>();
    const auto copiedTrack = copies.back().at ("id").get<std::string>();
    const auto copiedClips = copies.back().at ("clips");
    checkStates (f.track, "stretching");
    checkStates (copiedTrack, "stretching");
    CHECK (clipsOf (copiedTrack) == clipsOf (f.track));

    f.stretch.released = true;
    f.waitForStretching();
    checkStates (f.track, "ready");
    checkStates (copiedTrack, "ready");
    CHECK (f.stretch.calls == 2);

    const auto renderWithout = [&f] (const std::string& muted)
    {
        f.run ("track.setMute", {{"trackId", muted}, {"muted", true}});
        auto rendered = f.render (9);
        f.run ("edit.undo");
        return rendered;
    };
    const auto expected = renderWithout (copy);
    CHECK (expected.getMagnitude (0, expected.getNumSamples()) > 0.1f);
    CHECK (juce::exactlyEqual (largestDifference (renderWithout (original), expected), 0.0f));

    // Also a copy made when the audio is ready needs no stretching.
    const auto later = f.run ("track.duplicate", {{"trackIds", {original}}}).at ("tracks").back().at ("id");
    checkStates (later, "ready");
    f.run ("edit.undo");
    CHECK (f.stretch.calls == 2);

    // Another warp of the copy changes only the copy.
    const auto originalClips = clipsOf (f.track);
    f.setWarp (copiedClips[0].at ("id"), 150);
    CHECK (clipsOf (f.track) == originalClips); // still ready while the copy's new audio is made
    f.run ("clip.setWarp", {{"clipId", copiedClips[1].at ("id")}, {"enabled", false}});
    f.waitForStretching();
    CHECK (clipsOf (f.track) == originalClips);
    CHECK (clipsOf (copiedTrack)[0].at ("warp") == json{{"sourceBpm", 150.0}, {"state", "ready"}});
    CHECK_FALSE (clipsOf (copiedTrack)[1].contains ("warp"));
    CHECK (f.stretch.calls == 3);
    CHECK (juce::exactlyEqual (largestDifference (renderWithout (copy), expected), 0.0f));
    CHECK (largestDifference (renderWithout (original), expected) > 0.1f);

    // The copy does not depend on the original.
    f.run ("edit.undo");
    f.run ("edit.undo");
    f.run ("track.delete", {{"trackId", original}});
    checkStates (copiedTrack, "ready");
    CHECK (juce::exactlyEqual (largestDifference (f.render (9), expected), 0.0f));
    CHECK (f.stretch.calls == 3);
}

TEST_CASE ("T-132 stretched files are reused, replaced and deleted", "[clip-warp][stretch-cache]")
{
    vibe::test::TestEngine testEngine;
    const auto source = testEngine.tempDir().file ("loop.wav");
    REQUIRE (vibe::test::writeWav (source, drumLoop (4), renderRate, 24));
    const auto fileBytes = std::int64_t{96000 * 2 * 4}; // 2 s stretched to 4 s, 32-bit float

    using vibe::model::StretchedAudioCache;
    StretchedAudioCache cache (testEngine.engine(), 2 * fileBytes + 10000);
    {
        StretchedAudioCache::User user (cache);
        std::vector<juce::File> files;
        for (const double ratio : {2.0, 1.9999, 1.9998, 1.9997})
        {
            user.setWanted ({{source, ratio}, {source, ratio}});
            CHECK (user.waitUntilReady().error.empty());
            // The copy that was wanted until now may still be playing: it is not deleted at once.
            if (!files.empty())
                CHECK (files.back().exists());
            const auto file = cache.find ({source, ratio});
            REQUIRE (file.has_value());
            CHECK (readFile (*file).getNumSamples() == vibe::audio::stretchedLength (96000, ratio));
            files.push_back (*file);
        }
        CHECK (cache.completedCount() == 4);
        // The wanted one and the two used last are left after a while.
        for (int i = 0; i < 1000 && cache.readyCount() > 3; ++i)
            pumpMessageLoop (10);
        CHECK (cache.readyCount() == 3);
        CHECK_FALSE (files[0].exists());
        user.setWanted ({{source, 1.9998}});
        CHECK (user.waitUntilReady().error.empty());
        CHECK (cache.completedCount() == 4); // reused

        user.setWanted ({{testEngine.tempDir().file ("missing.wav"), 2.0}});
        CHECK_FALSE (user.waitUntilReady().error.empty());
        CHECK_FALSE (cache.find ({testEngine.tempDir().file ("missing.wav"), 2.0}).has_value());
    }
}

#if !JUCE_WINDOWS // a named mutex there, no lock file
TEST_CASE ("T-132 the folder of another engine is deleted only if its lock file proves that it is gone",
           "[clip-warp][stretch-cache]")
{
    vibe::test::TestEngine testEngine;
    const auto name = "vibe-stretched-0-" + juce::Uuid().toString(); // no engine has process id 0
    const auto folder = vibe::temporaryDirectory().getChildFile (name);
    REQUIRE (folder.getChildFile ("1.wav").create().wasOk());
#if JUCE_MAC
    const auto lockFile = juce::File ("~/Library/Caches/com.juce.locks").getChildFile (name);
#else
    const auto lockFile = juce::File ("/var/tmp").getChildFile (name);
#endif
    const auto startAnotherCache = [&] { vibe::model::StretchedAudioCache cache (testEngine.engine()); };

    startAnotherCache(); // no lock file: the engine may run without one
    CHECK (folder.getChildFile ("1.wav").existsAsFile());
    CHECK_FALSE (lockFile.exists());

    REQUIRE (lockFile.createDirectory().wasOk()); // cannot be opened as a file, not even by root
    startAnotherCache();
    CHECK (folder.getChildFile ("1.wav").existsAsFile());
    REQUIRE (lockFile.deleteFile());

    REQUIRE (lockFile.create().wasOk()); // left by a crash
    startAnotherCache();
    CHECK_FALSE (folder.exists());
    CHECK_FALSE (lockFile.exists());
}
#endif

TEST_CASE ("T-132 stretching can be cancelled and leaves no file behind", "[clip-warp][stretch-cache]")
{
    vibe::test::TestEngine testEngine;
    const auto source = testEngine.tempDir().file ("loop.wav");
    const auto target = testEngine.tempDir().file ("out/stretched.wav");
    REQUIRE (target.getParentDirectory().createDirectory().wasOk());
    REQUIRE (vibe::test::writeWav (source, drumLoop (4), renderRate, 24));
    const std::atomic<bool> cancel{true};
    std::atomic<std::int64_t> samplesDone{0};
    const auto result = vibe::audio::stretchAudioFile (source, target, {1.5}, cancel, samplesDone);
    CHECK_FALSE (result.ok);
    CHECK (result.cancelled);
    CHECK (target.getParentDirectory().getNumberOfChildFiles (juce::File::findFiles) == 0);
}

TEST_CASE ("T-132 a warped clip reports the state of its stretched audio and announces changes", "[clip-warp][state]")
{
    Fixture f (90);
    f.controlStretching();
    const auto id = f.audioClip (0, drumLoop (4));

    // A clip at its own tempo needs no copy.
    f.setWarp (id, 90);
    CHECK (f.warp() == json{{"sourceBpm", 90.0}, {"state", "ready"}});
    CHECK (f.announcedStateChanges() == 0);

    const auto result = f.dispatcher.dispatch ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 120}});
    REQUIRE (result.ok());
    CHECK (result.value().at ("clip").at ("warp") == json{{"sourceBpm", 120.0}, {"state", "stretching"}});
    CHECK (f.warp().at ("state") == "stretching");
    CHECK (f.announcedStateChanges() == 0); // the command's own project.changed says it
    const auto steps = f.undoSteps();

    f.stretch.released = true;
    REQUIRE (f.waitForState ("ready"));
    pumpMessageLoop (20);
    CHECK (f.announcedStateChanges() == 1);
    CHECK (f.announcedStateChanges() == 0);
    CHECK (f.undoSteps() == steps);
    CHECK (f.warp() == json{{"sourceBpm", 120.0}, {"state", "ready"}});
}

TEST_CASE ("T-132 the state of the stretched audio is not saved and not in version.diff",
           "[clip-warp][state][versions]")
{
    Fixture f (90);
    f.controlStretching();
    const auto id = f.audioClip (0, drumLoop (4));
    f.setWarp (id, sourceTempo);
    f.stretch.failWith ("no luck");
    const auto folder = f.testEngine.tempDir().file ("state.vibe");
    f.run ("project.save", {{"path", folder.getFullPathName().toStdString()}});
    f.run ("version.save", {{"name", "stretching"}});

    f.stretch.released = true;
    REQUIRE (f.waitForState ("failed"));
    CHECK (f.warp().at ("error") == "no luck");
    CHECK_FALSE (f.run ("project.get").at ("dirty").get<bool>());
    CHECK (f.run ("version.diff", {{"from", "v1"}, {"to", "current"}}).at ("changes").empty());
    for (const auto& file : folder.findChildFiles (juce::File::findFiles, true))
        if (!file.hasFileExtension ("wav"))
            CHECK_FALSE (file.loadFileAsString().contains ("no luck"));
}

TEST_CASE ("T-132 a failed stretch is tried again when there is a reason to", "[clip-warp][state]")
{
    Fixture f (90);
    f.controlStretching();
    f.stretch.bytesFree = 1000;
    f.stretch.failWith ("Not enough disk space", 5000);
    const auto id = f.audioClip (0, drumLoop (8));
    f.setWarp (id, sourceTempo);
    f.stretch.released = true;
    REQUIRE (f.waitForState ("failed"));
    CHECK (f.warp().at ("error") == "Not enough disk space");
    pumpMessageLoop (20);
    CHECK (f.announcedStateChanges() == 1);
    CHECK (f.stretch.calls == 1);
    const auto steps = f.undoSteps();

    SECTION ("not without one")
    {
        f.run ("track.rename", {{"trackId", f.track}, {"name", "Other"}});
        pumpMessageLoop (1500);
        CHECK (f.stretch.calls == 1);
        CHECK (f.warp().at ("state") == "failed");
    }
    SECTION ("clip.setWarp with the same values, without an undo step")
    {
        f.stretch.failWith ("");
        f.setWarp (id, sourceTempo);
        CHECK (f.undoSteps() == steps);
        REQUIRE (f.waitForState ("ready"));
        CHECK_FALSE (f.warp().contains ("error"));
        CHECK (f.stretch.calls == 2);
    }
    SECTION ("a change of the clip")
    {
        f.stretch.failWith ("");
        f.run ("clip.resize", {{"clipId", id}, {"length", 4}});
        REQUIRE (f.waitForState ("ready"));
        CHECK (f.stretch.calls == 2);
    }
    SECTION ("a change of the tempo")
    {
        f.stretch.failWith ("");
        f.setTempo (100);
        REQUIRE (f.waitForState ("ready"));
        CHECK (f.stretch.calls == 2);
    }
    SECTION ("more disk space")
    {
        f.stretch.failWith ("");
        f.stretch.bytesFree = 4000; // still too little
        pumpMessageLoop (1500);
        CHECK (f.stretch.calls == 1);
        f.stretch.bytesFree = 6000;
        REQUIRE (f.waitForState ("ready"));
        CHECK (f.stretch.calls == 2);
        CHECK (f.undoSteps() == steps);
        pumpMessageLoop (20);
        CHECK (f.announcedStateChanges() >= 1);
    }
}

TEST_CASE ("T-132 a stretch that runs out of memory fails without ending the engine", "[clip-warp][state]")
{
    Fixture f (90);
    f.controlStretching();
    f.stretch.throws = true;
    f.stretch.released = true;
    f.setWarp (f.audioClip (0, drumLoop (4)), sourceTempo);
    REQUIRE (f.waitForState ("failed"));
    CHECK (f.warp().at ("error").get<std::string>().rfind ("Stretching failed", 0) == 0);

    f.stretch.throws = false; // the worker thread is still there
    f.setTempo (100);
    CHECK (f.waitForState ("ready"));
}

TEST_CASE ("T-132 renders of a clip whose stretch fails say why and write nothing", "[clip-warp][render]")
{
    Fixture f (90);
    f.controlStretching();
    f.stretch.released = true;
    f.stretch.failWith ("Not enough disk space for a stretched copy (30 MB needed)");
    f.setWarp (f.audioClip (0, drumLoop (4)), sourceTempo);

    const auto target = f.testEngine.tempDir().file ("out.wav");
    const json path = target.getFullPathName().toStdString();
    const auto [method, params, code] = GENERATE_COPY (
        std::tuple{std::string ("project.render"), json{{"path", path}}, ErrorCode::ioError},
        std::tuple{std::string ("export.audio"), json{{"path", path}, {"format", "wav"}}, ErrorCode::ioError},
        std::tuple{std::string ("analysis.analyze"), json::object(), ErrorCode::internalError});
    const auto result = f.dispatcher.dispatch (method, params);
    INFO (method << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == code);
    CHECK (
        result.error().message.find ("Cannot make the audio of a warped or pitched clip: Not enough disk space for a "
                                     "stretched copy (30 MB needed)") != std::string::npos);
    CHECK_FALSE (target.exists());
}

TEST_CASE ("T-132 a render waits for a short stretch and gives up at once on a long one", "[clip-warp][render]")
{
    Fixture f (90);
    f.controlStretching();
    const auto id = f.audioClip (0, drumLoop (8)); // 4 s mono: 192000 samples, 256000 when stretched
    f.setWarp (id, sourceTempo);
    const auto target = f.testEngine.tempDir().file ("out.wav");
    const json path = target.getFullPathName().toStdString();

    SECTION ("too long")
    {
        f.cache().setWaitLimitSeconds (0.05);
        const auto [method, params] =
            GENERATE_COPY (std::pair{std::string ("project.render"), json{{"path", path}}},
                           std::pair{std::string ("export.audio"), json{{"path", path}, {"format", "wav"}}},
                           std::pair{std::string ("analysis.analyze"), json::object()});
        const auto result = f.dispatcher.dispatch (method, params);
        INFO (method << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::stillStretching);
        CHECK (result.error().data == json{{"clipIds", {id}}, {"estimatedSeconds", 1}});
        CHECK_FALSE (target.exists());
        // Not cancelled: the copy is ready later, and the same call works.
        f.stretch.released = true;
        REQUIRE (f.waitForState ("ready"));
        CHECK (f.dispatcher.dispatch (method, params).ok());
        CHECK (f.stretch.calls == 1);
    }
    SECTION ("the estimate was too low")
    {
        f.cache().setWaitLimitSeconds (0.6);
        const auto result = f.dispatcher.dispatch ("project.render", {{"path", path}});
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::stillStretching);
    }
    SECTION ("short")
    {
        juce::Timer::callAfterDelay (300, [&f] { f.stretch.released = true; });
        const auto result = f.dispatcher.dispatch ("project.render", {{"path", path}});
        INFO (result.toJson().dump());
        CHECK (result.ok());
        CHECK (target.existsAsFile());
    }
    SECTION ("a render without the clip does not wait")
    {
        f.cache().setWaitLimitSeconds (0.05);
        const auto other = f.run ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
        const json params{{"target", "tracks"}, {"trackIds", {other}}, {"start", 0}, {"end", 4}};
        CHECK_FALSE (f.dispatcher.shouldWaitForStretching ("analysis.analyze", params, true));
        CHECK (f.dispatcher.dispatch ("analysis.analyze", params).ok());
        CHECK_FALSE (f.warp().at ("state") == "ready");
    }
}

TEST_CASE ("T-132 a render ends when the message loop quits", "[clip-warp][render][shutdown]")
{
    Fixture f (90);
    f.controlStretching();
    std::string expected;
    double seconds = 1.0;
    SECTION ("while it waits for a stretch")
    {
        f.setWarp (f.audioClip (0, drumLoop (8)), sourceTempo);
        expected = "Cannot make the audio of a warped or pitched clip: The engine is shutting down";
    }
    SECTION ("while it renders")
    {
        expected = "Render failed: the engine is shutting down";
        seconds = 20000.0;
    }
    juce::Timer::callAfterDelay (700, [] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
    const auto file = f.testEngine.tempDir().file ("render.wav");
    const auto start = juce::Time::getMillisecondCounterHiRes();
    const auto result = vibe::renderToWav (
        f.project(), {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds)}, file);
    CHECK_FALSE (result.ok);
    CHECK (result.error == expected);
    CHECK_FALSE (file.exists());
    CHECK (juce::Time::getMillisecondCounterHiRes() - start < 10000.0);
}

//======================================================================================================================
TEST_CASE ("T-133 AC1 a pitched sine has the expected frequency and an unchanged length", "[clip-warp][clip-pitch]")
{
    const auto semitones = GENERATE (7, -12, 24, -24);
    const bool warped = GENERATE (false, true);
    CAPTURE (semitones, warped);
    Fixture f (90);
    const auto id = f.audioClip (0, vibe::test::sineBuffer (4.0, 440.0, renderRate, 1));
    if (warped)
        f.setWarp (id, sourceTempo);
    const auto before = f.clip (id);
    const auto beats = before.at ("length").get<double>();
    const auto seconds = beats * 60.0 / 90.0;

    auto clip = f.run ("clip.setPitch", {{"clipId", id}, {"semitones", semitones}}).at ("clip");
    CHECK (clip.at ("pitch") == json{{"semitones", semitones}, {"cents", 0.0}});
    clip.erase ("pitch");
    CHECK (clip == before); // length, offset and everything else

    const auto rendered = f.render (beats + 1.0);
    const auto expected = 440.0 * std::exp2 (semitones / 12.0);
    const auto error = cents (frequencyOf (rendered, 0.5, seconds - 0.5), expected);
    CAPTURE (error);
    CHECK (std::abs (error) < 5.0);
    const auto samples = [] (double at) { return static_cast<int> (at * renderRate); };
    CHECK (rendered.getRMSLevel (0, samples (seconds - 0.2), samples (0.1)) ==
           Approx (0.5 / std::sqrt (2.0)).epsilon (0.05));                                // it sounds to its end
    CHECK (rendered.getMagnitude (0, samples (seconds + 0.01), samples (0.3)) < 1.0e-4f); // and not longer
}

TEST_CASE ("T-133 AC1 cents are added to the semitones", "[clip-warp][clip-pitch]")
{
    Fixture f;
    const auto id = f.audioClip (0, vibe::test::sineBuffer (4.0, 440.0, renderRate, 1));
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", -3}, {"cents", 37.5}});
    const auto error = cents (frequencyOf (f.render (8), 0.5, 3.5), 440.0 * std::exp2 (-2.625 / 12.0));
    CAPTURE (error);
    CHECK (std::abs (error) < 2.0);
}

TEST_CASE ("T-133 AC1 the hits of a pitched drum loop stay in place", "[clip-warp][clip-pitch]")
{
    const auto semitones = GENERATE (5, -5);
    const auto tempo = GENERATE (120.0, 100.0);
    CAPTURE (semitones, tempo);
    Fixture f (tempo);
    const auto id = f.audioClip (4, drumLoop (16, renderRate, 2));
    f.setWarp (id, sourceTempo); // plays the file itself at 120 BPM
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", semitones}});
    const auto worst = worstHitErrorMs (f.render (20), 4, 16, tempo);
    CAPTURE (worst);
    CHECK (worst < toleranceMs);
}

TEST_CASE ("T-133 AC3 pitch undoes exactly and survives save and open", "[clip-warp][clip-pitch][project-file]")
{
    Fixture f;
    const auto id = f.audioClip (0, vibe::test::sineBuffer (2.0, 440.0, renderRate, 1));
    const auto natural = f.clip (id);
    CHECK_FALSE (natural.contains ("pitch"));
    f.undoable ("clip.setPitch", {{"clipId", id}, {"semitones", 7}, {"cents", -12.5}});
    f.undoable ("clip.setPitch", {{"clipId", id}, {"semitones", 0}});
    CHECK (f.clip (id) == natural);
    f.run ("edit.undo");

    const auto before = f.clip (id);
    CHECK (before.at ("pitch") == json{{"semitones", 7}, {"cents", -12.5}});
    const auto rendered = f.render (4);
    const auto folder = f.testEngine.tempDir().file ("pitch.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.new");
    f.run ("project.open", {{"path", folder}});
    CHECK (f.clip (id) == before);
    CHECK_FALSE (f.run ("project.get").at ("dirty").get<bool>());
    CHECK (juce::exactlyEqual (largestDifference (f.render (4), rendered), 0.0f));
}

TEST_CASE ("T-133 a pitch gesture is one undo step and applies every value", "[clip-warp][clip-pitch][gestures]")
{
    Fixture f;
    const auto id = f.audioClip (0, vibe::test::sineBuffer (2.0, 440.0, renderRate, 1));
    const auto before = f.snapshot();
    const auto steps = f.undoSteps();
    const auto drag = [&] (int semitones, const char* phase)
    {
        return f
            .run ("clip.setPitch",
                  {{"clipId", id}, {"semitones", semitones}, {"gesture", {{"id", "knob"}, {"phase", phase}}}})
            .at ("clip")
            .at ("pitch")
            .at ("semitones")
            .get<int>();
    };
    CHECK (drag (1, "begin") == 1);
    CHECK (drag (5, "update") == 5);
    CHECK (f.undoSteps() == steps);
    CHECK (std::abs (cents (frequencyOf (f.render (4), 0.3, 1.7), 440.0 * std::exp2 (5.0 / 12.0))) < 5.0);
    CHECK (drag (3, "end") == 3);
    CHECK (f.undoSteps() == steps + 1);
    f.run ("edit.undo");
    CHECK (f.snapshot() == before);
}

TEST_CASE ("T-133 clip.setPitch validation and no-ops", "[clip-warp][clip-pitch]")
{
    Fixture f;
    const auto id = f.audioClip (0, vibe::test::sineBuffer (1.0, 440.0, renderRate, 1));
    const auto midiTrack = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
    const auto midi = f.run ("clip.createMidi", {{"trackId", midiTrack}, {"start", 0}, {"length", 4}})
                          .at ("clip")
                          .at ("id")
                          .get<std::string>();
    f.fails ("clip.setPitch", {{"clipId", "nope"}, {"semitones", 1}}, "", ErrorCode::clipNotFound);
    f.fails ("clip.setPitch", {{"clipId", midi}, {"semitones", 1}}, "params.clipId");
    f.fails ("clip.setPitch", {{"clipId", id}, {"semitones", 25}}, "params.semitones");
    f.fails ("clip.setPitch", {{"clipId", id}, {"semitones", 1.5}}, "params.semitones");
    f.fails ("clip.setPitch", {{"clipId", id}, {"semitones", 1}, {"cents", 51}}, "params.cents");

    const auto steps = f.undoSteps();
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", 0}}); // its own pitch already
    CHECK (f.undoSteps() == steps);
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", 2}});
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", 2}, {"cents", 0}});
    CHECK (f.undoSteps() == steps + 1);
}

TEST_CASE ("T-133 a pitched clip reports the state of its audio and plays meanwhile", "[clip-warp][clip-pitch][state]")
{
    Fixture f (sourceTempo, vibe::AudioDeviceMode::nullRealtime);
    f.controlStretching();
    const auto id = f.audioClip (0, vibe::test::sineBuffer (3.0, 440.0, renderRate, 1));
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", 12}});
    const auto state = [&]
    {
        const auto clip = f.dispatcher.dispatch ("project.get").value().at ("tracks")[0].at ("clips")[0];
        return clip.at ("pitch").at ("state").get<std::string>();
    };
    CHECK (state() == "stretching");
    pumpMessageLoop (300);
    CHECK (std::abs (cents (frequencyOf (f.play (1.5), 0.2, 1.2), 440.0)) < 5.0); // the file itself
    CHECK (f.announcedStateChanges() == 0);
    f.stretch.released = true;
    for (int i = 0; i < 500 && state() != "ready"; ++i)
        pumpMessageLoop (10);
    CHECK (state() == "ready");
    CHECK (f.announcedStateChanges() == 1);
}

TEST_CASE ("T-133 split and duplicated clips keep the pitch and share its audio", "[clip-warp][clip-pitch]")
{
    Fixture f;
    const auto id = f.audioClip (0, vibe::test::sineBuffer (2.0, 440.0, renderRate, 1));
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", 4}});
    const auto whole = f.render (4);
    f.run ("clip.split", {{"clipId", id}, {"beat", 2}});
    f.run ("clip.duplicate", {{"clipId", id}, {"start", 8}});
    const auto clips = f.run ("project.get").at ("tracks")[0].at ("clips");
    REQUIRE (clips.size() == 3);
    for (const auto& clip : clips)
        CHECK (clip.at ("pitch").at ("semitones") == 4);
    CHECK (largestDifference (f.render (4), whole) < 1.0e-4f);
    CHECK (f.cache().completedCount() == 1);
}

TEST_CASE ("T-133 version.diff lists a changed pitch", "[clip-warp][clip-pitch][versions][diff]")
{
    Fixture f;
    const auto id = f.audioClip (0, drumLoop (4));
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("diff.vibe").getFullPathName().toStdString()}});
    f.run ("version.save", {{"name", "before"}});
    f.run ("clip.setPitch", {{"clipId", id}, {"semitones", 7}, {"cents", -12.5}});
    const auto changes = f.run ("version.diff", {{"from", "v1"}, {"to", "current"}}).at ("changes");
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].at ("kind") == "clipChanged");
    CHECK (changes[0].at ("property") == "pitch");
    CHECK (changes[0].at ("fromText") == "the file's own");
    CHECK (changes[0].at ("toText") == "+7 semitones -12.5 cents");
}
