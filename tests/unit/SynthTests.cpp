// T-128: the built-in synth's oscillators, noise, filter and envelopes.
// AC1: the synth at its defaults equals the synth before T-128 (support/OriginalSynth.h) bit for bit, also with
//      another or a moving `level`; the existing synth goldens are checked by their own tests.
// AC2: each parameter changes the render in the expected direction, by spectrum or envelope (table test).
// AC3: parameters change without clicks while a note sounds; presets load as one undo step.
// Also: aliasing, stability at extreme settings, short notes, voice stealing, determinism, no allocation, old projects.

#include "support/AllocationCounter.h"
#include "support/OriginalSynth.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/audio/BuiltinSynth.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::audio::BuiltinSynthPlugin;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double rate = 48000.0;

// Choice indexes.
constexpr double sine = 0;
constexpr double triangle = 1;
constexpr double saw = 2;
constexpr double square = 3;
constexpr double lowPass = 0;
constexpr double highPass = 1;
constexpr double bandPass = 2;

using Settings = std::vector<std::pair<std::string, double>>;
using Samples = std::vector<float>;

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

struct NoteEvent
{
    int sample = 0;
    int note = 60;
    float velocity = 1.0f; ///< 0 = note off
};

/** A project with one synth, which the tests also run directly, as the audio thread would. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;
    std::string synth;

    Fixture()
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Synth"}}).at ("track").at ("id");
        synth = call (dispatcher, "device.addInstrument", {{"trackId", track}}).at ("device").at ("id");
        pumpMessageLoop (5);
    }

    BuiltinSynthPlugin& plugin()
    {
        const auto location = vibe::model::findDevice (dispatcher.context().project()->edit(), synth);
        REQUIRE (location);
        auto* result = dynamic_cast<BuiltinSynthPlugin*> (location->plugin);
        REQUIRE (result != nullptr);
        return *result;
    }

    void set (const std::string& parameter, double value)
    {
        call (dispatcher, "device.setParameter", {{"deviceId", synth}, {"parameterId", parameter}, {"value", value}});
    }
    void set (const Settings& settings)
    {
        for (const auto& [parameter, value] : settings)
            set (parameter, value);
    }
    void loadPreset (const std::string& id)
    {
        call (dispatcher, "device.loadPreset", {{"deviceId", synth}, {"presetId", id}});
    }

    json parameters() { return call (dispatcher, "device.listParameters", {{"deviceId", synth}}).at ("parameters"); }
    json presets() { return call (dispatcher, "device.listPresets", {{"deviceId", synth}}).at ("presets"); }

    /** Plays the events from a reset synth. `beforeBlock (first sample)` runs before each block. */
    Samples play (int numSamples, const std::vector<NoteEvent>& events, int blockSize = 512, double sampleRate = rate,
                  const std::function<void (int)>& beforeBlock = {})
    {
        auto& synthPlugin = plugin();
        synthPlugin.initialise ({tracktion::TimePosition(), sampleRate, blockSize});
        juce::AudioBuffer<float> buffer (2, blockSize);
        tracktion::MidiMessageArray midi;
        midi.reserve (256);
        Samples result;
        result.reserve (static_cast<std::size_t> (numSamples));
        long allocations = 0;
        for (int start = 0; start < numSamples; start += blockSize)
        {
            if (beforeBlock)
                beforeBlock (start);
            const auto length = std::min (blockSize, numSamples - start);
            midi.clear();
            for (const auto& event : events)
                if (event.sample >= start && event.sample < start + length)
                    midi.addMidiMessage (event.velocity > 0.0f
                                             ? juce::MidiMessage::noteOn (1, event.note, event.velocity)
                                             : juce::MidiMessage::noteOff (1, event.note),
                                         (event.sample - start) / sampleRate, {});
            const tracktion::PluginRenderContext context (&buffer, juce::AudioChannelSet::stereo(), 0, length, &midi,
                                                          0.0, {}, true, false, false, false);
            {
                const vibe::test::ScopedAllocationCount count;
                synthPlugin.applyToBuffer (context);
                allocations += count.count();
            }
            for (int i = 0; i < length; ++i)
                result.push_back (buffer.getSample (0, i));
        }
        CHECK (allocations == 0);
        return result;
    }

    /** One note held for the whole length. */
    Samples hold (double seconds, int note = 60) { return play (int (seconds * rate), {{0, note, 1.0f}}); }
};

float peak (const Samples& samples, int from = 0, int to = -1)
{
    float result = 0.0f;
    const auto end = to < 0 ? samples.size() : static_cast<std::size_t> (to);
    for (auto i = static_cast<std::size_t> (from); i < end; ++i)
        result = std::max (result, std::abs (samples[i]));
    return result;
}

double rms (const Samples& samples, double fromSeconds, double toSeconds)
{
    double sum = 0.0;
    const auto from = static_cast<std::size_t> (fromSeconds * rate);
    const auto to = static_cast<std::size_t> (toSeconds * rate);
    REQUIRE (to <= samples.size());
    for (auto i = from; i < to; ++i)
        sum += static_cast<double> (samples[i]) * static_cast<double> (samples[i]);
    return std::sqrt (sum / static_cast<double> (to - from));
}

double db (double ratio)
{
    return 20.0 * std::log10 (std::max (ratio, 1e-12));
}

/** Amplitude of a frequency in [from, to) seconds (Hann window). */
double amplitudeAt (const Samples& samples, double hz, double from, double to)
{
    const auto first = static_cast<std::size_t> (from * rate);
    const auto count = static_cast<std::size_t> ((to - from) * rate);
    REQUIRE (first + count <= samples.size());
    double re = 0.0;
    double im = 0.0;
    double window = 0.0;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * double (i) / double (count));
        const auto angle = juce::MathConstants<double>::twoPi * hz * double (i) / rate;
        const auto x = w * static_cast<double> (samples[first + i]);
        re += x * std::cos (angle);
        im += x * std::sin (angle);
        window += w;
    }
    return 2.0 * std::hypot (re, im) / window;
}

/** Spectral centroid in Hz of [from, to) seconds. */
double centroid (const Samples& samples, double from, double to)
{
    const auto first = static_cast<std::size_t> (from * rate);
    const auto count = static_cast<std::size_t> ((to - from) * rate);
    REQUIRE (first + count <= samples.size());
    const float* channel = samples.data() + first;
    return vibe::analysis::measureSpectrum (std::span (&channel, 1), static_cast<std::int64_t> (count), rate)
        .centroidHz;
}

/** Largest jump of the waveform's slope from sample to sample: a click is a step, i.e. a jump of its own size. */
double roughness (const Samples& samples, int from, int to)
{
    double result = 0.0;
    for (int i = from; i < to; ++i)
    {
        const auto at = [&samples] (int index) { return double (samples[static_cast<std::size_t> (index)]); };
        result = std::max (result, std::abs (at (i) - 2.0 * at (i - 1) + at (i - 2)));
    }
    return result;
}
} // namespace

TEST_CASE ("T-128 AC1 the synth at its defaults equals the synth before it had parameters bit for bit",
           "[devices][synth]")
{
    Fixture f;
    for (const double sampleRate : {44100.0, 48000.0, 96000.0})
    {
        for (const int blockSize : {512, 64, 333})
        {
            // Random notes over the whole keyboard and velocity range, some shorter than the attack, up to about 25 at
            // once: also voice stealing.
            std::mt19937 random (static_cast<unsigned> (blockSize) + 7u);
            const auto pick = [&random] (int low, int high)
            { return low + static_cast<int> (random() % static_cast<unsigned> (high - low + 1)); };
            const auto length = static_cast<int> (sampleRate * 3.0);
            std::map<int, std::vector<NoteEvent>> bySample;
            for (int i = 0; i < 120; ++i)
            {
                const auto start = pick (0, length - 1);
                const auto note = pick (0, 127);
                const auto end = start + pick (0, i % 4 == 0 ? 300 : 60000);
                bySample[start].push_back ({start, note, static_cast<float> (pick (1, 127)) / 127.0f});
                bySample[end].push_back ({end, note, 0.0f});
            }
            std::vector<NoteEvent> events;
            for (const auto& [sample, list] : bySample)
                events.insert (events.end(), list.begin(), list.end());

            vibe::test::OriginalSynth original (sampleRate);
            Samples expected;
            auto next = events.begin();
            for (int i = 0; i < length; ++i)
            {
                for (; next != events.end() && next->sample == i; ++next)
                {
                    // The velocity a MIDI message carries (7 bits).
                    if (next->velocity > 0.0f)
                        original.startNote (
                            next->note, juce::MidiMessage::noteOn (1, next->note, next->velocity).getFloatVelocity());
                    else
                        original.releaseNote (next->note);
                }
                expected.push_back (original.next());
            }
            REQUIRE (peak (expected) > 0.5f);

            // `level`, the one parameter of the old synth: a new value every 0.1 s (at the next block), if more than
            // one.
            for (const auto& levels : {std::vector{0.0}, {-6.0}, {-6.0, -30.0, 0.0, -60.0, -3.0}})
            {
                const auto levelAt = [&levels, sampleRate] (int sample)
                { return levels[static_cast<std::size_t> (sample / (sampleRate * 0.1)) % levels.size()]; };
                const auto gainAt = [&levelAt] (int sample)
                { return juce::Decibels::decibelsToGain (static_cast<float> (levelAt (sample))); };

                f.set ("level", levels.front());
                const auto actual =
                    f.play (length, events, blockSize, sampleRate,
                            [&, current = levels.front()] (int start) mutable
                            {
                                if (const auto wanted = levelAt (start); !juce::exactlyEqual (wanted, current))
                                    f.set ("level", current = wanted);
                            });

                juce::SmoothedValue<float> gain (gainAt (0));
                gain.reset (sampleRate, 0.02); // the old synth's level ramp
                std::size_t different = 0;
                float largest = 0.0f;
                for (int i = 0; i < length; ++i)
                {
                    if (i % blockSize == 0)
                        gain.setTargetValue (gainAt (i));
                    const auto index = static_cast<std::size_t> (i);
                    const auto wanted = expected[index] * gain.getNextValue();
                    different += juce::exactlyEqual (wanted, actual[index]) ? 0u : 1u;
                    largest = std::max (largest, std::abs (wanted - actual[index]));
                }
                INFO (sampleRate << " Hz, blocks of " << blockSize << ", " << levels.size() << " level(s) from "
                                 << levels.front() << " dB: " << different << " samples differ, by up to " << largest);
#if JUCE_INTEL
                CHECK (different == 0);
#else
                CHECK (largest < 1.0e-5f); // the compiler may fuse multiply-adds differently in the two copies
#endif
            }
        }
    }
}

TEST_CASE ("T-128 AC2 every synth parameter changes the render in the expected direction", "[devices][synth]")
{
    struct Row
    {
        const char* parameter;
        double low;
        double high;
        const char* what; ///< what rises from low to high
        std::function<double (const Samples&)> measure;
        double minRise;
        double maxRise;
        Settings base;
        int noteOff = 48000; ///< sample; the render is 2 s of C4
    };

    constexpr auto c4 = 261.6255653005986;
    // Only oscillator 1, a sine through an open filter, constant level.
    const auto only1 = [] (Settings more)
    {
        Settings settings{{"osc1Waveform", sine}, {"osc2Level", 0}, {"filterCutoff", 20000}, {"ampEnvSustain", 100}};
        settings.insert (settings.end(), more.begin(), more.end());
        return settings;
    };
    const auto only2 = [&only1] (Settings more)
    {
        more.insert (more.end(), {{"osc1Level", 0}, {"osc2Level", 60}});
        return only1 (more);
    };
    const auto level = [] (double hz)
    { return [hz] (const Samples& s) { return db (amplitudeAt (s, hz, 0.4, 0.9)); }; };
    const auto rmsDb = [] (double from, double to)
    { return [from, to] (const Samples& s) { return db (rms (s, from, to)); }; };
    const auto brightness = [] (double from, double to)
    { return [from, to] (const Samples& s) { return std::log2 (centroid (s, from, to)); }; };
    /** Octaves (from 262 Hz) of the strongest of the given frequencies. */
    const auto pitchOctave = [] (const Samples& s)
    {
        std::pair<double, double> best{-1.0, 0.0};
        for (int octave = -3; octave <= 3; ++octave)
            best = std::max (best, {amplitudeAt (s, c4 * std::exp2 (octave), 0.4, 0.9), double (octave)});
        return best.second;
    };
    /** Cents from C4 of the strongest frequency within +-150 cents, in steps of 5. */
    const auto pitchCents = [] (const Samples& s)
    {
        std::pair<double, double> best{-1.0, 0.0};
        for (int cents = -150; cents <= 150; cents += 5)
            best = std::max (best, {amplitudeAt (s, c4 * std::exp2 (cents / 1200.0), 0.2, 1.0), double (cents)});
        return best.second;
    };
    /** Third (odd) harmonic of the oscillator, relative to its fundamental. */
    const auto harmonic = [] (int number)
    {
        return [number] (const Samples& s)
        { return db (amplitudeAt (s, number * c4, 0.4, 0.9) / amplitudeAt (s, c4, 0.4, 0.9)); };
    };
    /** Milliseconds until the note first reaches 90 % of its peak. */
    const auto riseTime = [] (const Samples& s)
    {
        const auto wanted = 0.9f * peak (s, 0, 48000);
        const auto it = std::find_if (s.begin(), s.end(), [wanted] (float x) { return std::abs (x) >= wanted; });
        return 1000.0 * double (it - s.begin()) / rate;
    };
    const Settings noise{{"osc1Level", 0}, {"osc2Level", 0}, {"noiseLevel", 100}, {"ampEnvSustain", 100}};
    const auto noiseWith = [&noise] (Settings more)
    {
        more.insert (more.begin(), noise.begin(), noise.end());
        return more;
    };
    const auto sweep = [&noiseWith] (Settings more)
    {
        more.insert (more.end(), {{"filterCutoff", 200}, {"filterEnvAmount", 5}});
        return noiseWith (more);
    };

    // Expected values: a sine has no harmonics; third harmonic of a triangle 1/9, of a saw 1/3, of a square 1/3;
    // second harmonic of a saw 1/2, of a square 0.
    const std::vector<Row> rows{
        {"level", -12, 0, "loudness in dB", rmsDb (0.4, 0.9), 11.9, 12.1, only1 ({})},
        {"osc1Waveform", sine, triangle, "3rd harmonic in dB", harmonic (3), 40, 300, only1 ({})},
        {"osc1Waveform", triangle, saw, "3rd harmonic in dB", harmonic (3), 9.0, 10.1, only1 ({})},
        {"osc1Waveform", square, saw, "2nd harmonic in dB", harmonic (2), 40, 300, only1 ({})},
        {"osc1Waveform", triangle, square, "3rd harmonic in dB", harmonic (3), 9.0, 10.1, only1 ({})},
        {"osc1Octave", -3, 3, "octave", pitchOctave, 6, 6, only1 ({})},
        {"osc1Octave", 0, 1, "octave", pitchOctave, 1, 1, only1 ({})},
        {"osc1Detune", -100, 100, "pitch in cents", pitchCents, 195, 205, only1 ({})},
        {"osc1Level", 25, 100, "loudness in dB", rmsDb (0.4, 0.9), 12.0, 12.1, only1 ({})},
        {"osc2Waveform", sine, square, "3rd harmonic in dB", harmonic (3), 40, 300, only2 ({})},
        {"osc2Octave", -1, 2, "octave", pitchOctave, 3, 3, only2 ({})},
        {"osc2Detune", 0, 50, "pitch in cents", pitchCents, 45, 55, only2 ({})},
        {"osc2Level", 25, 100, "loudness in dB", rmsDb (0.4, 0.9), 12.0, 12.1, only1 ({{"osc1Level", 0}})},
        {"noiseLevel", 0, 50, "level between harmonics in dB", level (1000), 30, 300, only1 ({})},
        {"filterType", lowPass, highPass, "brightness in octaves", brightness (0.4, 0.9), 2, 10,
         noiseWith ({{"filterCutoff", 1000}})},
        {"filterType", lowPass, bandPass, "brightness in octaves", brightness (0.4, 0.9), 0.5, 10,
         noiseWith ({{"filterCutoff", 1000}})},
        {"filterCutoff", 200, 5000, "brightness in octaves", brightness (0.4, 0.9), 2, 10, noise},
        // A sine at the cutoff leaves the filter with gain Q.
        {"filterResonance", 0.707, 7.07, "level at the cutoff in dB", rmsDb (0.4, 0.9), 19.5, 20.5,
         only1 ({{"filterCutoff", c4}})},
        {"filterEnvAmount", 0, 4, "brightness in octaves", brightness (0.4, 0.9), 2.5, 5,
         noiseWith ({{"filterCutoff", 200}, {"filterEnvSustain", 100}})},
        {"filterEnvAmount", -3, 0, "brightness in octaves", brightness (0.4, 0.9), 1, 5,
         noiseWith ({{"filterCutoff", 5000}, {"filterEnvSustain", 100}})},
        {"ampEnvAttack", 10, 400, "rise time in ms", riseTime, 330, 370, only1 ({})},
        {"ampEnvDecay", 50, 2000, "loudness after 0.4 s in dB", rmsDb (0.4, 0.5), 15, 300,
         only1 ({{"ampEnvSustain", 10}})},
        {"ampEnvSustain", 20, 80, "loudness while held in dB", rmsDb (0.4, 0.9), 12.0, 12.1, only1 ({})},
        {"ampEnvRelease", 100, 1500, "loudness 0.2 s after the end in dB", rmsDb (1.2, 1.3), 100, 300, only1 ({})},
        {"filterEnvAttack", 10, 800, "darkness at the start in octaves",
         [&] (const Samples& s) { return -brightness (0.05, 0.15) (s); }, 1, 10, sweep ({{"filterEnvSustain", 100}})},
        {"filterEnvDecay", 50, 2000, "brightness after 0.4 s in octaves", brightness (0.4, 0.5), 1, 10,
         sweep ({{"filterEnvSustain", 0}})},
        {"filterEnvSustain", 0, 100, "brightness while held in octaves", brightness (0.6, 0.9), 2.5, 10, sweep ({})},
        {"filterEnvRelease", 50, 2000, "brightness after the end in octaves", brightness (1.1, 1.3), 1, 10,
         sweep ({{"filterEnvSustain", 100}, {"ampEnvRelease", 2000}})},
    };

    Fixture f;
    std::map<std::string, int> tested;
    for (const auto& row : rows)
    {
        f.loadPreset ("program:0");
        f.set (row.base);
        const auto measureWith = [&] (double value)
        {
            f.set (row.parameter, value);
            return row.measure (f.play (96000, {{0, 60, 1.0f}, {row.noteOff, 60, 0.0f}}));
        };
        const auto low = measureWith (row.low);
        const auto high = measureWith (row.high);
        INFO (row.parameter << " " << row.low << " -> " << row.high << ": " << row.what << " " << low << " -> "
                            << high);
        CHECK (high - low >= row.minRise);
        CHECK (high - low <= row.maxRise);
        ++tested[row.parameter];
    }
    for (const auto& parameter : f.parameters())
    {
        INFO (parameter.at ("id"));
        CHECK (tested.count (parameter.at ("id").get<std::string>()) == 1);
    }
}

TEST_CASE ("T-128 AC2 filter shapes: 12 dB per octave, band-pass peak of 1", "[devices][synth]")
{
    Fixture f;
    f.set ({{"osc1Waveform", sine}, {"osc1Level", 100}, {"osc2Level", 0}, {"ampEnvSustain", 100}});
    f.set ("filterCutoff", 1046.5022612023945); // C6
    const auto gain = [&f] (double type, int note)
    {
        f.set ("filterType", type);
        return db (rms (f.hold (0.6, note), 0.3, 0.6) / (0.5 / std::sqrt (2.0)));
    };
    CHECK (std::abs (gain (lowPass, 36)) < 0.1);
    CHECK (std::abs (gain (lowPass, 84) + 3.0) < 0.1);
    CHECK (std::abs (gain (lowPass, 108) + 24.0) < 1.0);
    CHECK (std::abs (gain (highPass, 120)) < 0.1);
    CHECK (std::abs (gain (highPass, 84) + 3.0) < 0.1);
    CHECK (std::abs (gain (highPass, 60) + 24.0) < 1.0);
    CHECK (std::abs (gain (bandPass, 84)) < 0.1);
    CHECK (gain (bandPass, 60) < -8.0);
    CHECK (gain (bandPass, 108) < -8.0);
}

namespace
{
/** A parameter that jumps between two values while a low sine sounds. */
struct Jump
{
    std::string parameter;
    double from;
    double to;
    Settings more{};
};

/** A low sine is smooth, so a step anywhere in the synth stands out. */
const Settings smoothSound{{"osc1Waveform", sine}, {"osc2Level", 0}, {"filterCutoff", 20000}, {"ampEnvSustain", 80}};

/** Every parameter, from one end of its range to the other (choices: every pair without edges of its own). */
const std::vector<Jump>& jumps()
{
    static const std::vector<Jump> table{
        {"level", -60, 6},
        {"osc1Waveform", sine, triangle},
        {"osc1Octave", 0, 1},
        {"osc1Detune", -100, 100},
        {"osc1Level", 0, 100},
        {"osc2Waveform", sine, triangle, {{"osc2Level", 60}}},
        {"osc2Octave", 0, 1, {{"osc2Level", 60}}},
        {"osc2Detune", -100, 100, {{"osc2Level", 60}}},
        {"osc2Level", 0, 100},
        {"filterType", lowPass, highPass, {{"filterCutoff", 100}}},
        {"filterType", lowPass, bandPass, {{"filterCutoff", 400}}},
        {"filterType", highPass, bandPass, {{"filterCutoff", 100}}},
        {"filterCutoff", 20, 20000},
        {"filterResonance", 0.5, 10, {{"filterCutoff", 110}}},
        {"filterEnvAmount", 0, 8, {{"filterCutoff", 50}, {"filterEnvSustain", 100}}},
        {"filterEnvAmount", 0, -8, {{"filterCutoff", 5000}, {"filterEnvSustain", 100}}},
        {"ampEnvAttack", 1, 10000},
        {"ampEnvDecay", 1, 10000},
        {"ampEnvSustain", 0, 100},
        {"ampEnvRelease", 10000, 1},
        {"filterEnvAttack", 1, 10000, {{"filterEnvAmount", 4}, {"filterCutoff", 50}}},
        {"filterEnvDecay", 1, 10000, {{"filterEnvAmount", 4}, {"filterCutoff", 50}}},
        {"filterEnvSustain", 0, 100, {{"filterEnvAmount", 8}, {"filterCutoff", 50}}},
        {"filterEnvRelease", 1, 10000, {{"filterEnvAmount", 4}, {"filterCutoff", 50}}},
    };
    return table;
}
} // namespace

TEST_CASE ("T-128 AC3 parameters change without clicks while a note sounds", "[devices][synth]")
{
    Fixture f;
    constexpr int block = 480;
    for (const auto& jump : jumps())
    {
        f.loadPreset ("program:0");
        f.set (smoothSound);
        f.set (jump.more);
        f.set (jump.parameter, jump.from);
        // A2 for 1 s, then released, so the release parameters change during the release. A change every 70 ms.
        const auto samples = f.play (72000, {{0, 45, 1.0f}, {48000, 45, 0.0f}}, block, rate,
                                     [&, at = 0] (int start) mutable
                                     {
                                         if (start > 0 && start % (7 * block) == 0)
                                             f.set (jump.parameter, ++at % 2 == 1 ? jump.to : jump.from);
                                     });
        // The largest unavoidable value: the sine's own curvature at full level, A3, +6 dB and Q 10 is below 0.004.
        INFO (jump.parameter << " " << jump.from << " <-> " << jump.to << ", peak " << peak (samples));
        CHECK (peak (samples) > 0.05f);
        CHECK (roughness (samples, 480, 48000) < 0.01);
        CHECK (roughness (samples, 48000, 72000) < 0.01);
    }

    SECTION ("noise fades in and out")
    {
        f.loadPreset ("program:0");
        f.set ({{"osc1Level", 0}, {"osc2Level", 0}, {"filterCutoff", 20000}, {"ampEnvSustain", 100}});
        const auto samples = f.play (9600, {{0, 60, 1.0f}}, block, rate,
                                     [&f] (int start)
                                     {
                                         if (start == 4800)
                                             f.set ("noiseLevel", 100);
                                     });
        CHECK (juce::exactlyEqual (peak (samples, 0, 4800), 0.0f));
        CHECK (peak (samples, 4800, 4848) < 0.05f); // 1 of 20 ms
        CHECK (peak (samples, 5760, 9600) > 0.3f);
    }

    SECTION ("a preset loaded while a note sounds")
    {
        f.loadPreset ("program:0");
        f.set (smoothSound);
        const auto samples = f.play (48000, {{0, 45, 1.0f}}, block, rate,
                                     [&f] (int start)
                                     {
                                         if (start == 24000)
                                             f.loadPreset ("program:1"); // sine + a little filtered square
                                     });
        CHECK (roughness (samples, 480, 48000) < 0.02);
    }
}

TEST_CASE ("T-128 AC3 automation of every synth parameter renders without clicks", "[devices][synth][automation]")
{
    Fixture f;
    auto& d = f.dispatcher;
    // A2 for 2 beats (1 s at 120 BPM); 1.5 s are rendered.
    const auto clip = call (d, "clip.createMidi", {{"trackId", f.track}, {"start", 0}, {"length", 4}}).at ("clip");
    call (d, "notes.add",
          {{"clipId", clip.at ("id")},
           {"notes", json::array ({{{"pitch", 45}, {"start", 0}, {"length", 2}, {"velocity", 127}}})}});
    const auto render = [&f]
    {
        pumpMessageLoop (5);
        const auto file = f.testEngine.tempDir().file ("automated.wav");
        vibe::RenderOptions options;
        options.sampleRate = rate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (1.5));
        const auto result = vibe::renderToWav (*f.dispatcher.context().project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::WavAudioFormat wav;
        const std::unique_ptr<juce::AudioFormatReader> reader (
            wav.createReaderFor (file.createInputStream().release(), true));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        return Samples (buffer.getReadPointer (0), buffer.getReadPointer (0) + buffer.getNumSamples());
    };

    std::map<std::string, int> tested;
    for (const auto& jump : jumps())
    {
        INFO (jump.parameter << " " << jump.from << " <-> " << jump.to);
        f.loadPreset ("program:0");
        f.set (smoothSound);
        f.set (jump.more);
        const auto normalized = [&] (double value)
        {
            f.set (jump.parameter, value);
            return call (d, "device.getParameter", {{"deviceId", f.synth}, {"parameterId", jump.parameter}})
                .at ("parameter")
                .at ("normalized")
                .get<double>();
        };
        const auto to = normalized (jump.to);
        const auto from = normalized (jump.from);
        const auto plain = render();

        const json lane{{"trackId", f.track}, {"target", "device:" + f.synth + ":" + jump.parameter}};
        json points = json::array();
        for (const auto& [beat, value] :
             {std::pair{0.0, from}, {0.5, from}, {0.501, to}, {1.2, to}, {1.201, from}, {2.2, from}, {2.201, to}})
            points.push_back ({{"beat", beat}, {"value", value}});
        auto withPoints = lane;
        withPoints["points"] = points;
        call (d, "automation.setPoints", withPoints);
        const auto automated = render();
        call (d, "automation.removePoints", lane);

        REQUIRE (automated.size() == plain.size());
        double difference = 0.0;
        for (std::size_t i = 0; i < plain.size(); ++i)
            difference = std::max (difference, std::abs (double (plain[i]) - double (automated[i])));
        // Attack and decay are over when the values jump.
        const juce::String id (jump.parameter);
        if (!id.endsWith ("Attack") && !id.endsWith ("Decay") && id != "filterEnvRelease")
            CHECK (difference > 0.01);
        CHECK (roughness (automated, 480, static_cast<int> (automated.size())) < 0.01);
        ++tested[jump.parameter];
    }
    for (const auto& parameter : f.parameters())
    {
        const auto id = parameter.at ("id").get<std::string>();
        INFO (id);
        CHECK ((tested.count (id) == 1 || id == "noiseLevel")); // noise has no smooth sound to compare with
    }
}

TEST_CASE ("T-128 AC3 the synth's presets load as one undo step and survive save and open",
           "[commands][devices][presets][synth][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto presets = f.presets();
    REQUIRE (presets.size() >= 4);
    CHECK (presets[0].at ("name") == "Init");
    const auto defaults = f.parameters();

    std::vector<json> sounds;
    for (std::size_t i = 0; i < presets.size(); ++i)
    {
        INFO (presets[i].dump());
        CHECK (presets[i].at ("id") == "program:" + std::to_string (i));
        CHECK (presets[i].at ("kind") == "program");
        f.set ({{"level", -20}, {"osc2Detune", 33}}); // a preset sets every parameter
        const auto before = f.parameters();
        f.loadPreset (presets[i].at ("id"));
        const auto after = f.parameters();
        CHECK (std::find (sounds.begin(), sounds.end(), after) == sounds.end());
        sounds.push_back (after);

        call (d, "edit.undo"); // one step
        CHECK (f.parameters() == before);
        call (d, "edit.redo");
        CHECK (f.parameters() == after);

        // Audible and not clipping for a single loud note, silent some time after it.
        const auto samples = f.play (144000, {{0, 48, 1.0f}, {48000, 48, 0.0f}});
        CHECK (peak (samples) > 0.1f);
        CHECK (peak (samples) < 1.0f);
        CHECK (juce::exactlyEqual (peak (samples, 143000), 0.0f));
    }
    CHECK (sounds.front() == defaults);

    const auto file = f.testEngine.tempDir().file ("synth.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", file}});
    call (d, "project.open", {{"path", file}});
    pumpMessageLoop();
    CHECK (f.parameters() == sounds.back());
}

TEST_CASE ("T-128 the factory presets only name parameters of the synth, within their range",
           "[devices][presets][synth]")
{
    Fixture f;
    const auto parameters = f.parameters();
    for (const auto& preset : vibe::model::synthPresets())
    {
        for (const auto& value : preset.values)
        {
            INFO (preset.name << ": " << value.parameterId);
            const auto it = std::find_if (parameters.begin(), parameters.end(), [&value] (const json& p)
                                          { return p.at ("id").get<std::string>() == value.parameterId; });
            REQUIRE (it != parameters.end());
            CHECK (value.value >= it->at ("minValue").get<double>());
            CHECK (value.value <= it->at ("maxValue").get<double>());
        }
    }
}

TEST_CASE ("T-128 version.diff reports changed synth parameters", "[versions][synth]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto file = f.testEngine.tempDir().file ("diff.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", file}});
    const auto version = call (d, "version.save", {{"name", "before"}}).at ("version").at ("id");
    f.set ("filterType", bandPass);
    f.set ("ampEnvRelease", 900);
    const auto changes = call (d, "version.diff", {{"from", version}, {"to", "current"}}).at ("changes");
    REQUIRE (changes.size() == 2);
    CHECK (changes[0].at ("parameterId") == "filterType");
    CHECK (changes[0].at ("toText") == "Band-pass");
    CHECK (changes[1].at ("parameterId") == "ampEnvRelease");
    CHECK (changes[1].at ("to") == 900.0);
}

TEST_CASE ("T-128 parameters set by text and normalized; octaves are whole", "[commands][devices][parameters][synth]")
{
    Fixture f;
    const auto setTo = [&f] (const char* parameter, const char* key, const json& value)
    {
        return call (f.dispatcher, "device.setParameter",
                     {{"deviceId", f.synth}, {"parameterId", parameter}, {key, value}})
            .at ("parameter");
    };
    CHECK (setTo ("osc1Waveform", "text", "square").at ("value") == square);
    CHECK (setTo ("filterType", "text", "Band-pass").at ("value") == bandPass);
    CHECK (setTo ("filterCutoff", "text", "1.2 kHz").at ("value") == 1200.0);
    CHECK (setTo ("ampEnvAttack", "text", "0.25 s").at ("value") == 250.0);
    CHECK (setTo ("osc1Detune", "text", "-7 cents").at ("value") == -7.0);
    CHECK (setTo ("filterEnvAmount", "text", "2.5 oct").at ("value") == 2.5);
    const auto octave = setTo ("osc1Octave", "text", "-2");
    CHECK (octave.at ("value") == -2.0);
    CHECK (octave.at ("text") == "-2 oct");
    CHECK (octave.at ("type") == "continuous");
    CHECK (octave.at ("steps") == 7);
    CHECK (setTo ("osc1Octave", "normalized", 0.64).at ("value") == 1.0);
}

TEST_CASE ("T-128 a project saved before the synth had parameters opens with the defaults, unchanged",
           "[commands][devices][synth]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto defaults = f.parameters();
    f.set ("level", -6);
    const auto path = f.testEngine.tempDir().file ("old.vibe");
    call (d, "project.save", {{"path", path.getFullPathName().toStdString()}});

    const auto projectFile = path.getChildFile ("project.tracktionedit");
    auto xml = juce::parseXML (projectFile);
    REQUIRE (xml != nullptr);
    int removed = 0;
    const std::function<void (juce::XmlElement&)> strip = [&] (juce::XmlElement& element)
    {
        if (element.getStringAttribute ("type") == "vibeSynth")
            for (int i = element.getNumAttributes(); --i >= 0;)
                if (const auto name = element.getAttributeName (i); name.startsWith ("vibe") && name != "vibeLevelDb")
                {
                    element.removeAttribute (name);
                    ++removed;
                }
        for (auto* child : element.getChildIterator())
            strip (*child);
    };
    strip (*xml);
    CHECK (removed == int (BuiltinSynthPlugin::numParameters) - 1);
    REQUIRE (xml->writeTo (projectFile));

    call (d, "project.open", {{"path", path.getFullPathName().toStdString()}});
    pumpMessageLoop();
    auto expected = defaults;
    expected[0] = call (d, "device.getParameter", {{"deviceId", f.synth}, {"parameterId", "level"}}).at ("parameter");
    CHECK (expected[0].at ("value") == -6.0);
    CHECK (f.parameters() == expected);
    CHECK_FALSE (call (d, "project.get").at ("dirty").get<bool>());
    CHECK_FALSE (call (d, "edit.getHistory").at ("canUndo").get<bool>());
}

TEST_CASE ("T-128 bright waveforms alias little", "[devices][synth]")
{
    // A7 (3520 Hz): harmonics from the 7th are beyond 24 kHz and fold back in between the others. Without band limiting
    // the first of them has -17 dB (saw, square) or -34 dB (triangle).
    Fixture f;
    f.set ({{"osc1Level", 100}, {"osc2Level", 0}, {"filterCutoff", 20000}, {"ampEnvSustain", 100}});
    constexpr double fundamental = 3520.0;
    for (const auto& [waveform, maxAliasDb] : {std::pair{saw, -36.0}, {square, -42.0}, {triangle, -60.0}})
    {
        f.set ("osc1Waveform", waveform);
        const auto samples = f.hold (1.0, 105);
        const auto reference = amplitudeAt (samples, fundamental, 0.4, 0.9);
        double worst = 0.0;
        for (int harmonic = 7; harmonic < 60; ++harmonic) // beyond 24 kHz
        {
            const auto folded = std::abs (std::remainder (harmonic * fundamental, rate));
            if (folded < 16000.0)
                worst = std::max (worst, amplitudeAt (samples, folded, 0.4, 0.9));
        }
        INFO ("waveform " << waveform << ": worst alias " << db (worst / reference) << " dB");
        CHECK (db (worst / reference) < maxAliasDb);
    }
}

TEST_CASE ("T-128 the synth stays stable at extreme settings and ends in silence", "[devices][synth]")
{
    Fixture f;
    std::mt19937 random (128);
    const auto parameters = f.parameters();
    const auto extreme = [&]
    {
        for (const auto& parameter : parameters)
        {
            const auto id = parameter.at ("id").get<std::string>();
            if (id == "level" || id == "ampEnvRelease")
                continue;
            f.set (id, parameter.at (random() % 2 == 0 ? "minValue" : "maxValue").get<double>());
        }
    };
    for (const double sampleRate : {22050.0, 48000.0, 192000.0})
    {
        std::vector<NoteEvent> events;
        for (int i = 0; i < 16; ++i)
            events.push_back ({i * 700, i * 127 / 15, 1.0f});
        for (int i = 0; i < 16; ++i)
            events.push_back ({60000 + i, i * 127 / 15, 0.0f});
        const auto samples = f.play (120000, events, 512, sampleRate,
                                     [&] (int start)
                                     {
                                         if (start < 60000)
                                             extreme();
                                     });
        const auto finite = std::all_of (samples.begin(), samples.end(), [] (float x) { return std::isfinite (x); });
        CHECK (finite);
        INFO (sampleRate << " Hz: peak " << peak (samples));
        // 16 voices of 1.5 (two oscillators and noise at half scale) with a filter gain of 10.
        CHECK (peak (samples) < 240.0f);
        CHECK (juce::exactlyEqual (peak (samples, 100000), 0.0f));
    }
}

TEST_CASE ("T-128 notes shorter than the attack swell and fade without a click", "[devices][synth]")
{
    Fixture f;
    f.set ({{"osc1Waveform", sine},
            {"osc2Level", 0},
            {"ampEnvAttack", 100},
            {"ampEnvRelease", 50},
            {"filterEnvAttack", 200},
            {"filterEnvAmount", 4}});
    const auto shortNote = f.play (9600, {{0, 45, 1.0f}, {960, 45, 0.0f}}); // 20 ms: a fifth of the attack
    const auto longNote = f.play (9600, {{0, 45, 1.0f}});
    CHECK (peak (shortNote) > 0.03f);
    CHECK (peak (shortNote) < 0.3f * peak (longNote));
    CHECK (roughness (shortNote, 2, 9600) < 0.001);
    CHECK (peak (shortNote, 960, 3300) > 0.0f); // the release takes its full 50 ms
    CHECK (juce::exactlyEqual (peak (shortNote, 960 + 2400 + 2), 0.0f));

    // On and off at the same sample: silent, and the voice is free again.
    CHECK (juce::exactlyEqual (peak (f.play (4800, {{100, 60, 1.0f}, {100, 60, 0.0f}})), 0.0f));
}

TEST_CASE ("T-128 a stolen voice fades out", "[devices][synth]")
{
    Fixture f;
    // 16 long notes: A1 first (the oldest) and much louder than the rest; the 17th note steals it.
    f.set ({{"osc1Waveform", sine}, {"osc2Level", 0}, {"ampEnvSustain", 100}, {"ampEnvAttack", 20}});
    std::vector<NoteEvent> events{{0, 33, 1.0f}};
    for (int i = 1; i <= 16; ++i)
        events.push_back ({i < 16 ? i : 24000 + 1090 / 4, 34, 0.01f}); // the steal is near a crest of the A1
    const auto samples = f.play (48000, events);
    CHECK (peak (samples, 20000, 24000) > 0.25f);
    CHECK (peak (samples, 26000, 48000) < 0.1f);
    CHECK (roughness (samples, 24000, 25000) < 0.01);

    // A whole chord stealing a whole chord at once.
    events.clear();
    for (int i = 0; i < 32; ++i)
        events.push_back ({i < 16 ? 0 : 24000, 30 + i % 16, 0.3f});
    CHECK (roughness (f.play (48000, events), 480, 48000) < 0.01);
}

TEST_CASE ("T-128 renders repeat bit for bit and do not depend on the block size", "[devices][synth]")
{
    Fixture f;
    f.set ({{"noiseLevel", 40},
            {"osc2Waveform", square},
            {"osc2Detune", 9},
            {"filterEnvAmount", 5},
            {"filterResonance", 6},
            {"filterCutoff", 300}});
    const std::vector<NoteEvent> events{
        {0, 48, 1.0f}, {1000, 55, 0.7f}, {1000, 60, 0.7f}, {9000, 48, 0.0f}, {15000, 55, 0.0f}};
    const auto first = f.play (24000, events, 512);
    CHECK (f.play (24000, events, 512) == first);
    CHECK (f.play (24000, events, 77) == first);
    CHECK (f.play (24000, events, 2048) == first);

    // Two notes at once have different noise: together 3 dB louder than one, not 6.
    f.loadPreset ("program:0");
    f.set ({{"osc1Level", 0}, {"osc2Level", 0}, {"noiseLevel", 100}});
    const auto one = rms (f.play (48000, {{0, 60, 1.0f}}), 0.5, 1.0);
    const auto two = rms (f.play (48000, {{0, 60, 1.0f}, {0, 64, 1.0f}}), 0.5, 1.0);
    CHECK (std::abs (db (two / one) - 3.0) < 0.5);
}

TEST_CASE ("T-128 the synth reports its release as the tail", "[devices][synth]")
{
    Fixture f;
    CHECK (std::abs (f.plugin().getTailLength() - 0.15) < 1e-6);
    f.set ("ampEnvRelease", 4000);
    CHECK (std::abs (f.plugin().getTailLength() - 4.0) < 1e-6);
}
