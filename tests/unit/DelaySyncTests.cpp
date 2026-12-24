// T-146: the delay synced to the project tempo.
// AC1: at 120 BPM 1/8 repeats every 250 ms, after a change to 90 BPM every 333.3 ms, within 1 ms, offline and live.
// AC2: every note value, straight, dotted and triplet, has the right time (table test); switching sync undoes, keeps
// the
//      milliseconds and survives save and open.
// AC3: with sync off the delay is the one before T-146 (compared with that algorithm here; the golden is checked by
//      "T-046 AC1 golden: delay with fixed parameters").
// Also: tempo changes without clicks or pitch jumps, tempo changes inside the song, the longest delay, reset, no
// allocation, projects from before T-146, version.diff.

#include "support/AllocationCounter.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/BuiltinEffects.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"
#include "vibe/model/Transport.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;
using Delay = vibe::audio::BuiltinDelayPlugin;

namespace
{
constexpr double rate = 48000.0;
using Samples = std::vector<float>;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** A project with one audio track and a delay on it. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher;
    std::string track;
    std::string delay;

    explicit Fixture (vibe::AudioDeviceMode mode = vibe::AudioDeviceMode::none)
        : testEngine (mode)
        , dispatcher (testEngine.engine())
    {
        call (dispatcher, "project.new", {{"tempoBpm", 120}});
        track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        delay = call (dispatcher, "device.addEffect", {{"trackId", track}, {"pluginId", "delay"}})
                    .at ("device")
                    .at ("id")
                    .get<std::string>();
    }

    tracktion::Edit& edit() { return dispatcher.context().requireProject().edit(); }

    json set (const std::string& parameter, const char* key, const json& value)
    {
        return call (dispatcher, "device.setParameter", {{"deviceId", delay}, {"parameterId", parameter}, {key, value}})
            .at ("parameter");
    }

    json get (const std::string& parameter)
    {
        return call (dispatcher, "device.getParameter", {{"deviceId", delay}, {"parameterId", parameter}})
            .at ("parameter");
    }

    json parameters() { return call (dispatcher, "device.listParameters", {{"deviceId", delay}}).at ("parameters"); }

    void setTempo (double bpm) { call (dispatcher, "transport.setTempo", {{"tempoBpm", bpm}}); }

    /** An audio clip with one impulse at its first sample, at this beat. */
    void addImpulse (double beat)
    {
        const auto file = testEngine.tempDir().file ("impulse" + juce::Uuid().toString() + ".wav");
        juce::AudioBuffer<float> impulse (1, 480);
        impulse.clear();
        impulse.setSample (0, 0, 0.8f);
        REQUIRE (vibe::test::writeWav (file, impulse, rate, 32));
        call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (file)}, {"start", beat}});
    }

    /** The left channel of an offline render of the first seconds. */
    Samples render (double seconds, int blockSize = 512)
    {
        const auto file = testEngine.tempDir().file ("render" + juce::Uuid().toString() + ".wav");
        vibe::RenderOptions options;
        options.sampleRate = rate;
        options.blockSize = blockSize;
        options.bitDepth = 32;
        const auto result = vibe::renderToWav (
            dispatcher.context().requireProject(),
            tracktion::TimeRange (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds)), file,
            options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        return {buffer.getReadPointer (0), buffer.getReadPointer (0) + buffer.getNumSamples()};
    }
};

/** Where the signal has impulses: the loudest sample of each group above `threshold`. */
std::vector<int> impulsesIn (const Samples& samples, float threshold = 0.01f)
{
    std::vector<int> found;
    constexpr int sameImpulse = 48; // 1 ms
    for (int i = 0; i < static_cast<int> (samples.size()); ++i)
    {
        const auto level = std::abs (samples[static_cast<std::size_t> (i)]);
        if (level <= threshold)
            continue;
        if (found.empty() || i - found.back() > sameImpulse)
            found.push_back (i);
        else if (level > std::abs (samples[static_cast<std::size_t> (found.back())]))
            found.back() = i;
    }
    return found;
}

/** The delay run directly, as the audio thread would; in the project's Edit, so with its tempo. Creating it records
   undo actions outside a command, so no commands may follow: setTempo() changes the tempo as the command does. */
struct DirectDelay
{
    static constexpr int blockSize = 480; // 10 ms

    explicit DirectDelay (Fixture& f, double sampleRateToUse = rate)
        : edit (f.edit())
        , sampleRate (sampleRateToUse)
        , plugin (f.edit().getPluginCache().createNewPlugin (Delay::xmlTypeName, {}))
        , effect (dynamic_cast<Delay*> (plugin.get()))
    {
        REQUIRE (effect != nullptr);
        plugin->initialise ({tracktion::TimePosition(), sampleRate, blockSize});
    }

    void set (std::size_t parameter, double value)
    {
        effect->storedValueOf (effect->parameter (parameter))->setValue (static_cast<float> (value), nullptr);
        REQUIRE (juce::exactlyEqual (effect->value (parameter), static_cast<float> (value)));
    }

    void setTempo (double bpm) { vibe::model::setTempo (edit, bpm); }

    /** Only the first repeat, only the delayed sound. */
    void setWetOnly()
    {
        set (Delay::feedback, 0);
        set (Delay::mix, 100);
    }

    /** Processes whole blocks of `input` (left and right the same); counts the allocations of the plugin. */
    Samples process (const Samples& input)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        Samples output;
        output.reserve (input.size());
        for (std::size_t start = 0; start + blockSize <= input.size(); start += blockSize)
        {
            for (int ch = 0; ch < 2; ++ch)
                buffer.copyFrom (ch, 0, input.data() + start, blockSize);
            const auto from = tracktion::TimePosition::fromSeconds (static_cast<double> (position) / sampleRate);
            const tracktion::PluginRenderContext context (
                &buffer, juce::AudioChannelSet::stereo(), 0, blockSize, nullptr, 0.0,
                {from, tracktion::TimeDuration::fromSeconds (blockSize / sampleRate)}, true, false, true, false);
            {
                const vibe::test::ScopedAllocationCount count;
                plugin->applyToBuffer (context);
                allocations += count.count();
            }
            position += blockSize;
            for (int i = 0; i < blockSize; ++i)
                REQUIRE (juce::exactlyEqual (buffer.getSample (0, i), buffer.getSample (1, i)));
            output.insert (output.end(), buffer.getReadPointer (0), buffer.getReadPointer (0) + blockSize);
        }
        return output;
    }

    /** The next samples of a 1 kHz sine (10 periods per block at 48 kHz). */
    Samples sine (int blocks)
    {
        Samples samples (static_cast<std::size_t> (blocks) * blockSize);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] =
                0.5f * static_cast<float> (std::sin (juce::MathConstants<double>::twoPi * 1000.0 *
                                                     static_cast<double> (position + std::int64_t (i)) / sampleRate));
        return samples;
    }

    /** One impulse, then silence, `seconds` long in whole blocks. */
    Samples impulse (double seconds) const
    {
        Samples samples (static_cast<std::size_t> (std::ceil (seconds * sampleRate / blockSize)) * blockSize, 0.0f);
        samples[0] = 0.8f;
        return samples;
    }

    tracktion::Edit& edit;
    double sampleRate;
    tracktion::Plugin::Ptr plugin;
    Delay* effect = nullptr;
    std::int64_t position = 0;
    long allocations = 0;
};

float largestStep (const Samples& samples)
{
    float largest = 0.0f;
    for (std::size_t i = 1; i < samples.size(); ++i)
        largest = std::max (largest, std::abs (samples[i] - samples[i - 1]));
    return largest;
}

int zeroCrossings (const float* samples, int count)
{
    int crossings = 0;
    for (int i = 1; i < count; ++i)
        crossings += (samples[i] >= 0.0f) != (samples[i - 1] >= 0.0f) ? 1 : 0;
    return crossings;
}

/** Records everything the engine sends to the (null) audio device. */
class CaptureTap final : public vibe::audio::OutputTap
{
public:
    explicit CaptureTap (double seconds)
        : samples (static_cast<std::size_t> (seconds * rate), 0.0f)
    {
    }

    void outputBlock (std::int64_t, const float* const* channels, int, int numSamples) noexcept override
    {
        auto at = written.load (std::memory_order_relaxed);
        for (int i = 0; i < numSamples && at < samples.size(); ++i)
            samples[at++] = channels[0][i];
        written.store (at, std::memory_order_release);
    }

    [[nodiscard]] Samples recorded() const
    {
        return {samples.begin(), samples.begin() + static_cast<std::ptrdiff_t> (written.load())};
    }

private:
    Samples samples;
    std::atomic<std::size_t> written{0};
};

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

/** The impulses from `first` on are `intervalMs` apart, within 1 ms, and there are at least `atLeast` of them. */
void checkRepeats (const std::vector<int>& impulses, std::size_t first, double intervalMs, std::size_t atLeast)
{
    REQUIRE (impulses.size() >= first + atLeast);
    for (std::size_t i = first; i < first + atLeast; ++i)
    {
        const auto ms = (impulses[i] - impulses[first]) * 1000.0 / rate;
        INFO ("repeat " << i - first << " after " << ms << " ms");
        CHECK (std::abs (ms - static_cast<double> (i - first) * intervalMs) <= 1.0);
    }
}
} // namespace

TEST_CASE ("T-146 AC1 offline: 1/8 repeats every 250 ms at 120 BPM and every 333.3 ms after a change to 90 BPM",
           "[devices][effects][delay][sync]")
{
    Fixture f;
    f.set ("sync", "text", "On");
    f.set ("noteValue", "text", "1/8");
    f.set ("feedback", "value", 60);
    f.addImpulse (0);

    for (const auto blockSize : {512, 64})
    {
        INFO ("block size " << blockSize);
        f.setTempo (120);
        checkRepeats (impulsesIn (f.render (1.6, blockSize)), 0, 250.0, 6);
        f.setTempo (90);
        checkRepeats (impulsesIn (f.render (1.6, blockSize)), 0, 1000.0 / 3.0, 5);
    }
}

TEST_CASE ("T-146 AC1 live: the repeats follow a tempo change during playback and equal the offline render",
           "[devices][effects][delay][sync][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    auto* device = f.testEngine.engineHost().nullAudioDevice();
    REQUIRE (device != nullptr);
    REQUIRE (juce::exactlyEqual (device->getCurrentSampleRate(), rate));
    f.set ("sync", "text", "On");
    f.set ("noteValue", "text", "1/8");
    f.set ("feedback", "value", 60);
    f.addImpulse (1);
    f.addImpulse (16);
    pumpMessageLoop (300); // let Tracktion settle its device and playback graph

    /** Plays from this beat for these seconds. */
    const auto play = [&] (double beat, double seconds, const std::function<void()>& during)
    {
        CaptureTap tap (seconds + 2.0);
        call (f.dispatcher, "transport.setPosition", {{"position", beat}});
        pumpMessageLoop (100);
        const ScopedTap attached (*device, tap);
        call (f.dispatcher, "transport.play");
        during();
        pumpMessageLoop (static_cast<int> (seconds * 1000.0));
        call (f.dispatcher, "transport.stop");
        pumpMessageLoop (50);
        return impulsesIn (tap.recorded());
    };

    const auto before = play (0, 2.2, [] {});
    checkRepeats (before, 0, 250.0, 5);

    // The tempo changes 0.5 s before the second impulse, while the project plays: the delay is not restarted.
    const auto after = play (14, 2.2,
                             [&]
                             {
                                 pumpMessageLoop (300);
                                 f.setTempo (90);
                             });
    checkRepeats (after, 0, 1000.0 / 3.0, 4);

    // The same distances, to the sample, as offline.
    const auto offline = impulsesIn (f.render (2.5));
    REQUIRE (offline.size() >= 4);
    for (std::size_t i = 0; i < 4; ++i)
        CHECK (after[i] - after[0] == offline[i] - offline[0]);
}

TEST_CASE ("T-146 AC2 every note value, dotted and triplet, has the right time", "[devices][effects][delay][sync]")
{
    struct Row
    {
        const char* text;
        double at120Ms;
        double at90Ms;
    };
    const std::array<Row, Delay::numNoteValues> table{{
        {"1/1", 2000.0, 2666.6667},
        {"1/1 dotted", 3000.0, 4000.0},
        {"1/1 triplet", 1333.3333, 1777.7778},
        {"1/2", 1000.0, 1333.3333},
        {"1/2 dotted", 1500.0, 2000.0},
        {"1/2 triplet", 666.6667, 888.8889},
        {"1/4", 500.0, 666.6667},
        {"1/4 dotted", 750.0, 1000.0},
        {"1/4 triplet", 333.3333, 444.4444},
        {"1/8", 250.0, 333.3333},
        {"1/8 dotted", 375.0, 500.0},
        {"1/8 triplet", 166.6667, 222.2222},
        {"1/16", 125.0, 166.6667},
        {"1/16 dotted", 187.5, 250.0},
        {"1/16 triplet", 83.3333, 111.1111},
        {"1/32", 62.5, 83.3333},
        {"1/32 dotted", 93.75, 125.0},
        {"1/32 triplet", 41.6667, 55.5556},
    }};

    Fixture f;
    for (std::size_t i = 0; i < table.size(); ++i)
    {
        const auto set = f.set ("noteValue", "text", table[i].text);
        CHECK (set.at ("text") == table[i].text);
        CHECK (set.at ("value") == static_cast<double> (i));
    }

    DirectDelay direct (f);
    direct.setWetOnly();
    direct.set (Delay::sync, 1);
    for (std::size_t i = 0; i < table.size(); ++i)
    {
        const auto& row = table[i];
        direct.set (Delay::noteValue, static_cast<double> (i));
        for (const auto& [bpm, ms] : {std::pair{120.0, row.at120Ms}, {90.0, row.at90Ms}})
        {
            INFO (row.text << " at " << bpm << " BPM");
            direct.setTempo (bpm);
            direct.plugin->reset();
            const auto found = impulsesIn (direct.process (direct.impulse (ms / 1000.0 + 0.1)));
            REQUIRE (found.size() == 1);
            CHECK (std::abs (found[0] * 1000.0 / rate - ms) < 0.02); // a sample
        }
    }
    CHECK (direct.allocations == 0);
}

TEST_CASE ("T-146 AC2 switching sync is one undo step, keeps the milliseconds and survives save and open",
           "[commands][devices][effects][delay][sync][undo][project]")
{
    Fixture f;
    f.addImpulse (0);
    f.set ("time", "value", 100);
    f.set ("noteValue", "text", "1/4 triplet");
    const auto off = f.parameters();
    const auto echo = [&]
    {
        const auto found = impulsesIn (f.render (0.45));
        REQUIRE (found.size() >= 2);
        return found[1] - found[0];
    };
    CHECK (echo() == 4800);

    f.set ("sync", "text", "on");
    const auto on = f.parameters();
    CHECK (f.get ("sync").at ("text") == "On");
    CHECK (f.get ("time").at ("value") == 100.0);
    CHECK (echo() == 16000); // 333.3 ms

    call (f.dispatcher, "edit.undo");
    pumpMessageLoop();
    CHECK (f.parameters() == off);
    CHECK (echo() == 4800);
    call (f.dispatcher, "edit.redo");
    pumpMessageLoop();
    CHECK (f.parameters() == on);

    const auto path = pathOf (f.testEngine.tempDir().file ("synced.vibe"));
    call (f.dispatcher, "project.save", {{"path", path}});
    const auto version = call (f.dispatcher, "version.save", {{"name", "synced"}}).at ("version").at ("id");
    call (f.dispatcher, "project.open", {{"path", path}});
    pumpMessageLoop();
    CHECK (f.parameters() == on);
    CHECK (echo() == 16000);

    f.set ("sync", "text", "Off"); // back to the milliseconds
    CHECK (echo() == 4800);
    const auto changes = call (f.dispatcher, "version.diff", {{"from", version}, {"to", "current"}}).at ("changes");
    INFO (changes.dump());
    REQUIRE (changes.size() == 1);
    CHECK (changes.at (0).at ("description").get<std::string>().find ("Sync") != std::string::npos);
}

TEST_CASE ("T-146 AC3 with sync off the delay sounds as before, also while the time moves and at any tempo",
           "[devices][effects][delay][sync]")
{
    Fixture f;
    f.setTempo (77);
    DirectDelay direct (f);
    direct.set (Delay::noteValue, 4);
    direct.set (Delay::feedback, 50);
    direct.set (Delay::mix, 40);

    // The delay before T-146, without its smoothing of mix and feedback (which do not change here).
    Samples line (static_cast<std::size_t> (2.0 * rate) + 2, 0.0f);
    std::size_t write = 0;
    juce::SmoothedValue<double> samplesBack;
    samplesBack.reset (rate, 0.05);
    samplesBack.setCurrentAndTargetValue (100.0 * rate / 1000.0);
    const auto before = [&] (const Samples& input, double ms)
    {
        samplesBack.setTargetValue (ms * rate / 1000.0);
        Samples output;
        for (const auto in : input)
        {
            auto read = static_cast<double> (write) - samplesBack.getNextValue();
            if (read < 0.0)
                read += static_cast<double> (line.size());
            const auto index = static_cast<std::size_t> (read) % line.size();
            const auto fraction = static_cast<float> (read - std::floor (read));
            const auto delayed = line[index] + fraction * (line[(index + 1) % line.size()] - line[index]);
            line[write] = in + 0.5f * delayed;
            output.push_back (0.6f * in + 0.4f * delayed);
            write = (write + 1) % line.size();
        }
        return output;
    };

    float difference = 0.0f;
    for (const auto ms : {100.0, 130.0, 130.0, 57.5, 1999.0, 1.0, 400.0})
    {
        direct.set (Delay::time, ms);
        const auto input = direct.sine (ms > 1000.0 ? 250 : 30);
        const auto expected = before (input, ms);
        const auto actual = direct.process (input);
        for (std::size_t i = 0; i < input.size(); ++i)
            difference = std::max (difference, std::abs (actual[i] - expected[i]));
    }
    INFO ("largest difference " << difference);
    CHECK (difference < 2.0e-6f);
}

TEST_CASE ("T-146 a tempo, note value or sync change makes no click and no pitch jump",
           "[devices][effects][delay][sync][smoothing]")
{
    Fixture f;
    DirectDelay direct (f);
    direct.setWetOnly();
    direct.set (Delay::sync, 1);
    direct.process (direct.sine (100));
    const auto steady = largestStep (direct.process (direct.sine (10)));

    const auto checkChange = [&] (const char* what)
    {
        const auto output = direct.process (direct.sine (12));
        INFO (what << ": largest step " << largestStep (output) << ", steady " << steady);
        CHECK (largestStep (output) <= 1.1f * steady);
        // 1 kHz has 20 zero crossings in 10 ms. (A glide over 83 ms within 50 ms would play backwards.)
        for (int block = 0; block < 12; ++block)
        {
            const auto crossings =
                zeroCrossings (output.data() + block * DirectDelay::blockSize, DirectDelay::blockSize);
            INFO ("block " << block << ": " << crossings << " zero crossings");
            CHECK (std::abs (crossings - 20) <= 1);
        }
    };
    direct.setTempo (90); // 250 -> 333.3 ms
    checkChange ("tempo");
    direct.set (Delay::noteValue, 14); // 1/16 triplet
    checkChange ("note value");
    direct.set (Delay::sync, 0); // 111.1 -> 250 ms
    checkChange ("sync off");
    direct.set (Delay::sync, 1);
    checkChange ("sync on");

    // A new tempo in every block, as from a tempo control that is being dragged.
    float worst = 0.0f;
    for (int i = 0; i < 40; ++i)
    {
        direct.setTempo (91.3 + i);
        worst = std::max (worst, largestStep (direct.process (direct.sine (1))));
    }
    CHECK (worst <= 1.1f * steady);

    // It ends at the last one: 1/16 triplet at 130.3 BPM.
    direct.process (Samples (std::size_t (DirectDelay::blockSize) * 50, 0.0f));
    const auto found = impulsesIn (direct.process (direct.impulse (0.2)));
    REQUIRE (found.size() == 1);
    CHECK (std::abs (found[0] / rate - 60.0 / 130.3 / 6.0) < 0.0001);
    CHECK (direct.allocations == 0);
}

TEST_CASE ("T-146 sound already in the delay line repeats at the new time after a tempo change",
           "[devices][effects][delay][sync]")
{
    Fixture f;
    DirectDelay direct (f);
    direct.setWetOnly();
    direct.set (Delay::sync, 1);
    auto input = direct.impulse (0.1);
    CHECK (impulsesIn (direct.process (input)).empty());
    direct.setTempo (90);
    const auto found = impulsesIn (direct.process (Samples (std::size_t (DirectDelay::blockSize) * 30, 0.0f)));
    REQUIRE (found.size() == 1);
    CHECK (found[0] == 16000 - 4800);
}

TEST_CASE ("T-146 the repeats follow tempo changes inside the song", "[devices][effects][delay][sync]")
{
    Fixture f;
    f.set ("sync", "text", "On");
    f.set ("feedback", "value", 50);
    f.addImpulse (0);
    f.addImpulse (6); // 3 s
    // Commands set one tempo for the whole song; project files may hold more. (After the last command, because this
    // records an undo step; the clips keep their times.)
    auto& tempos = f.edit().tempoSequence;
    tempos.insertTempo (tracktion::BeatPosition::fromBeats (4), 90.0, 0.0f); // at 2 s
    tempos.updateTempoData();
    const auto found = impulsesIn (f.render (4.5));
    REQUIRE (found.size() >= 8);
    checkRepeats (found, 0, 250.0, 4);
    const auto second = std::find_if (found.begin(), found.end(), [] (int at) { return at > 2.99 * rate; });
    checkRepeats (found, static_cast<std::size_t> (second - found.begin()), 1000.0 / 3.0, 3);
}

TEST_CASE ("T-146 the longest note value at the slowest tempo fits, at every sample rate",
           "[devices][effects][delay][sync]")
{
    Fixture f;
    const auto refused = f.dispatcher.dispatch ("transport.setTempo", {{"tempoBpm", Delay::minTempoBpm - 0.1}});
    CHECK_FALSE (refused.ok()); // the delay line is as long as the slowest tempo needs
    f.setTempo (Delay::minTempoBpm);
    CHECK (juce::exactlyEqual (Delay::maxSyncedTimeMs, 18000.0));
    for (const auto sampleRate : {44100.0, 48000.0, 96000.0})
    {
        INFO (sampleRate);
        DirectDelay direct (f, sampleRate);
        direct.setWetOnly();
        direct.set (Delay::sync, 1);
        direct.set (Delay::noteValue, 1); // 1/1 dotted: 6 beats of 3 s
        const auto found = impulsesIn (direct.process (direct.impulse (18.1)));
        REQUIRE (found.size() == 1);
        CHECK (found[0] == static_cast<int> (18.0 * sampleRate));
        CHECK (direct.effect->getTailLength() >= 18.0);
    }
}

TEST_CASE ("T-146 a reset silences the delay line", "[devices][effects][delay][sync]")
{
    Fixture f;
    DirectDelay direct (f);
    direct.setWetOnly();
    const auto loud = [&] { return Samples (std::size_t (DirectDelay::blockSize) * 40, 0.5f); };
    const auto silence = Samples (std::size_t (DirectDelay::blockSize) * 300, 0.0f);
    direct.process (loud());
    const auto isSilent = [&]
    {
        const auto output = direct.process (silence);
        return std::all_of (output.begin(), output.end(), [] (float x) { return juce::exactlyEqual (x, 0.0f); });
    };
    direct.plugin->reset();
    CHECK (isSilent());
    direct.process (loud());
    direct.plugin->initialise ({tracktion::TimePosition(), rate, DirectDelay::blockSize});
    direct.set (Delay::time, 1);
    CHECK (isSilent());
}

TEST_CASE ("T-146 a project saved before the delay had sync opens unchanged",
           "[commands][devices][effects][delay][sync][project]")
{
    Fixture f;
    auto& d = f.dispatcher;
    f.addImpulse (0);
    f.set ("time", "value", 123.4);
    const auto parameters = f.parameters();
    const auto sound = f.render (0.6);
    const auto path = f.testEngine.tempDir().file ("old.vibe");
    call (d, "project.save", {{"path", pathOf (path)}});

    const auto projectFile = path.getChildFile ("project.tracktionedit");
    auto xml = juce::parseXML (projectFile);
    REQUIRE (xml != nullptr);
    int removed = 0;
    const std::function<void (juce::XmlElement&)> strip = [&] (juce::XmlElement& element)
    {
        for (const auto* name : {"vibeSync", "vibeNoteValue"})
            if (element.hasAttribute (name))
            {
                element.removeAttribute (name);
                ++removed;
            }
        for (auto* child : element.getChildIterator())
            strip (*child);
    };
    strip (*xml);
    CHECK (removed == 2);
    REQUIRE (xml->writeTo (projectFile));

    call (d, "project.open", {{"path", pathOf (path)}});
    pumpMessageLoop();
    CHECK (f.parameters() == parameters);
    CHECK_FALSE (call (d, "project.get").at ("dirty").get<bool>());
    CHECK_FALSE (call (d, "edit.getHistory").at ("canUndo").get<bool>());
    CHECK (f.render (0.6) == sound);

    // The same for a plugin state from before (Tracktion restores one into an existing device).
    DirectDelay direct (f);
    direct.set (Delay::sync, 1);
    juce::ValueTree old (tracktion::IDs::PLUGIN);
    old.setProperty ("vibeTime", 80.0, nullptr);
    direct.plugin->restorePluginStateFromValueTree (old);
    CHECK (juce::exactlyEqual (direct.effect->value (Delay::time), 80.0f));
    CHECK (juce::exactlyEqual (direct.effect->value (Delay::sync), 0.0f));
}
