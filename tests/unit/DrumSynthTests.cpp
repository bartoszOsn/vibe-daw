// T-144: the built-in drum synth (BuiltinDrumSynth.h, DrumVoices.h) and drumSynth.getWaveform.
// AC1: each drum on its General MIDI key with its expected spectrum (table test); golden of all eight.
// AC2: the closed hi-hat cuts the open one within 10 ms.
// AC3: every parameter changes the render in the expected direction, undoes and survives save/open (table test).
// Also: velocity, retriggering, headroom, aliasing, sample rates, tails, jumps and mute, determinism, automation, no
// allocation, extreme settings, the waveform query.
// T-145: the drum synth's kits and its analysis.audition.
// AC1: the kits are listed, load as one undo step and do not clip with all drums at once at velocity 127.
// AC2: the audition of each kit returns a description, and the kits differ clearly in spectrum or length.

#include "support/AllocationCounter.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/Audition.h"
#include "vibe/analysis/DrumKitDescription.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/audio/BuiltinDrumSynth.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/BuiltinPresets.h"
#include "vibe/model/Devices.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::audio::BuiltinDrumSynthPlugin;
using vibe::audio::Drum;
using vibe::audio::drumNotes;
using vibe::audio::numDrums;
using vibe::commands::CommandDispatcher;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double rate = 48000.0;
constexpr int second = 48000;

constexpr int kick = 36;
constexpr int snare = 38;
constexpr int clap = 39;
constexpr int closedHat = 42;
constexpr int openHat = 46;
constexpr int lowTom = 45;
constexpr int highTom = 50;
constexpr int cymbal = 49;

/** Names of the drums, in the order of drumNotes. */
const std::vector<std::string> drumNames{"kick",    "snare",  "clap",    "closedHat",
                                         "openHat", "lowTom", "highTom", "cymbal"};

using Samples = std::vector<float>;

struct Stereo
{
    Samples left;
    Samples right;
    bool operator== (const Stereo&) const = default;
};

struct NoteEvent
{
    int sample = 0;
    int note = 60;
    float velocity = 1.0f; ///< 0 = note off
};

json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

struct PlayOptions
{
    int blockSize = 512;
    double sampleRate = rate;
    std::function<void (int)> beforeBlock{};                                ///< gets the first sample of each block
    std::function<void (int, tracktion::MidiMessageArray&)> midi{};         ///< may add to the MIDI of a block
    std::function<double (int)> playhead = [] (int s) { return s / rate; }; ///< seconds at the start of a block
    std::function<bool (int)> runs = [] (int) { return true; };             ///< false: a block without the plugin
};

/** A project with one drum synth, which the tests also run directly, as the audio thread would. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;
    std::string device;

    Fixture()
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Drums"}}).at ("track").at ("id");
        device = call (dispatcher, "device.addInstrument", {{"trackId", track}, {"pluginId", "drumSynth"}})
                     .at ("device")
                     .at ("id");
        pumpMessageLoop (5);
    }

    BuiltinDrumSynthPlugin& plugin()
    {
        const auto location = vibe::model::findDevice (dispatcher.context().project()->edit(), device);
        REQUIRE (location);
        auto* result = dynamic_cast<BuiltinDrumSynthPlugin*> (location->plugin);
        REQUIRE (result != nullptr);
        return *result;
    }

    void set (const std::string& parameter, double value)
    {
        call (dispatcher, "device.setParameter", {{"deviceId", device}, {"parameterId", parameter}, {"value", value}});
    }
    json parameters() { return call (dispatcher, "device.listParameters", {{"deviceId", device}}).at ("parameters"); }
    json waveform (const std::string& drum, int points = 256)
    {
        return call (dispatcher, "drumSynth.getWaveform", {{"deviceId", device}, {"drum", drum}, {"points", points}});
    }

    /** Plays the events from a reset drum synth. */
    Stereo play (int numSamples, const std::vector<NoteEvent>& events, const PlayOptions& options = {})
    {
        auto& synth = plugin();
        const auto blockSize = options.blockSize;
        synth.initialise ({tracktion::TimePosition(), options.sampleRate, blockSize});
        juce::AudioBuffer<float> buffer (2, blockSize);
        tracktion::MidiMessageArray midi;
        midi.reserve (256);
        Stereo result;
        long allocations = 0;
        for (int start = 0; start < numSamples; start += blockSize)
        {
            if (options.beforeBlock)
                options.beforeBlock (start);
            const auto length = std::min (blockSize, numSamples - start);
            midi.clear();
            for (const auto& event : events)
                if (event.sample >= start && event.sample < start + length)
                    midi.addMidiMessage (event.velocity > 0.0f
                                             ? juce::MidiMessage::noteOn (10, event.note, event.velocity)
                                             : juce::MidiMessage::noteOff (10, event.note),
                                         (event.sample - start) / options.sampleRate, {});
            if (options.midi)
                options.midi (start, midi);
            const auto time = tracktion::TimePosition::fromSeconds (options.playhead (start));
            const tracktion::PluginRenderContext context (
                &buffer, juce::AudioChannelSet::stereo(), 0, length, &midi, 0.0,
                {time, tracktion::TimeDuration::fromSeconds (length / options.sampleRate)}, true, false, false, false);
            synth.prepareForNextBlock (time); // as the graph does, also for a plugin it does not run
            buffer.clear();
            if (options.runs (start))
            {
                const vibe::test::ScopedAllocationCount count;
                synth.applyToBuffer (context);
                allocations += count.count();
            }
            for (int i = 0; i < length; ++i)
            {
                result.left.push_back (buffer.getSample (0, i));
                result.right.push_back (buffer.getSample (1, i));
            }
        }
        CHECK (allocations == 0);
        return result;
    }

    /** One hit of a drum, the left channel. */
    Samples hit (int note, double seconds = 1.0, float velocity = 1.0f)
    {
        return play (int (seconds * rate), {{0, note, velocity}}).left;
    }
};

/** Without printing every sample if they differ. */
template <typename Audio>
bool same (const Audio& a, const Audio& b)
{
    return a == b;
}

float peak (const Samples& samples, int from = 0, int to = -1)
{
    float result = 0.0f;
    const auto end = to < 0 ? samples.size() : static_cast<std::size_t> (to);
    for (auto i = static_cast<std::size_t> (from); i < end; ++i)
        result = std::max (result, std::abs (samples[i]));
    return result;
}

double rms (const Samples& samples)
{
    double sum = 0.0;
    for (const auto sample : samples)
        sum += static_cast<double> (sample) * static_cast<double> (sample);
    return std::sqrt (sum / static_cast<double> (samples.size()));
}

double db (double ratio)
{
    return 20.0 * std::log10 (std::max (ratio, 1e-12));
}

/** The spectrum of a hit that starts at the first sample. Half a window of silence goes first: the analysis window
   would otherwise fade the attack in and hide it. */
vibe::analysis::SpectrumStats spectrumOf (const Samples& samples, double sampleRate = rate, bool startsWithHit = true)
{
    Samples padded (startsWithHit ? std::size_t (vibe::analysis::spectrumFftSize (sampleRate) / 2) : 0u, 0.0f);
    padded.insert (padded.end(), samples.begin(), samples.end());
    const float* channel = padded.data();
    return vibe::analysis::measureSpectrum (std::span (&channel, 1), static_cast<std::int64_t> (padded.size()),
                                            sampleRate);
}

/** Share of the energy between two frequencies, 0..1. */
double share (const vibe::analysis::SpectrumStats& spectrum, double fromHz, double toHz)
{
    double sum = 0.0;
    for (std::size_t i = 0; i < spectrum.powerSpectrum.size(); ++i)
        if (const auto hz = double (i) * spectrum.binWidthHz; hz >= fromHz && hz < toHz)
            sum += spectrum.powerSpectrum[i];
    return sum / spectrum.totalPower;
}

double strongestHz (const vibe::analysis::SpectrumStats& spectrum)
{
    const auto& power = spectrum.powerSpectrum;
    return double (std::max_element (power.begin(), power.end()) - power.begin()) * spectrum.binWidthHz;
}

/** Milliseconds after which less than 1 % of the energy is left. */
double lengthMs (const Samples& samples)
{
    double left = 0.0;
    for (const auto sample : samples)
        left += double (sample) * double (sample);
    const auto limit = 0.01 * left;
    std::size_t i = 0;
    for (; i < samples.size() && left > limit; ++i)
        left -= double (samples[i]) * double (samples[i]);
    return 1000.0 * double (i) / rate;
}

/** The partials of the hats and of the cymbal (DrumVoices.cpp). They are square waves: lines at every odd multiple. */
const std::vector<double> hatPartials{410.6, 608.8, 739.2, 1045.4, 1080.0, 1600.0};
const std::vector<double> cymbalPartials{287.3, 371.9, 455.1, 562.7, 683.3, 819.5};

/** The tuning (whole semitones) at which the lines of the partials fit the spectrum from 5 to 12 kHz best. */
double tuneOf (const Samples& samples, const std::vector<double>& partials)
{
    const auto spectrum = spectrumOf (samples);
    std::pair<double, double> best{-1.0, 0.0};
    for (int tune = -24; tune <= 24; ++tune)
    {
        double sum = 0.0;
        int count = 0;
        for (const auto partial : partials)
        {
            const auto hz = partial * std::exp2 (tune / 12.0);
            for (int number = 1; number * hz < 12000.0; number += 2)
            {
                if (number * hz < 5000.0)
                    continue;
                sum += spectrum.powerSpectrum[std::size_t (std::lround (number * hz / spectrum.binWidthHz))];
                ++count;
            }
        }
        best = std::max (best, {count > 0 ? sum / count : 0.0, double (tune)});
    }
    return best.second;
}

/** Largest jump of the waveform's slope from sample to sample: a click is a step, i.e. a jump of its own size. */
double roughness (const Samples& samples, int from, int to)
{
    double result = 0.0;
    for (int i = std::max (2, from); i < to; ++i)
    {
        const auto at = [&samples] (int index) { return double (samples[static_cast<std::size_t> (index)]); };
        result = std::max (result, std::abs (at (i) - 2.0 * at (i - 1) + at (i - 2)));
    }
    return result;
}
} // namespace

TEST_CASE ("T-144 AC1 each drum sounds on its General MIDI key with a spectrum in its expected range",
           "[devices][drumsynth]")
{
    struct Row
    {
        const char* drum;
        int note;
        double bandLowHz; ///< at least minShare of the energy lies in this band
        double bandHighHz;
        double minShare;
        double strongestLowHz; ///< the strongest frequency
        double strongestHighHz;
        double minMs; ///< length (99 % of the energy)
        double maxMs;
    };
    const std::vector<Row> rows{
        {"kick", kick, 20, 120, 0.75, 40, 70, 80, 400},
        {"snare", snare, 1000, 12000, 0.35, 160, 230, 40, 250}, // the tone is the strongest line, the wires are wide
        {"clap", clap, 600, 3000, 0.75, 800, 2000, 40, 250},
        {"closedHat", closedHat, 5000, 20000, 0.95, 5000, 18000, 5, 50},
        {"openHat", openHat, 5000, 20000, 0.95, 5000, 18000, 100, 400},
        {"lowTom", lowTom, 60, 150, 0.8, 75, 120, 80, 400},
        {"highTom", highTom, 120, 280, 0.8, 140, 210, 60, 350},
        {"cymbal", cymbal, 2500, 20000, 0.95, 2500, 16000, 400, 1800},
    };
    REQUIRE (rows.size() == numDrums);

    Fixture f;
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        const auto& row = rows[i];
        CHECK (row.note == drumNotes[i]);
        const auto samples = f.hit (row.note, 3.0);
        const auto spectrum = spectrumOf (samples);
        INFO (row.drum << ": peak " << db (double (peak (samples))) << " dB, "
                       << 100.0 * share (spectrum, row.bandLowHz, row.bandHighHz) << " % in the band, strongest "
                       << strongestHz (spectrum) << " Hz, centroid " << spectrum.centroidHz << " Hz, "
                       << lengthMs (samples) << " ms");
        CHECK (db (double (peak (samples))) > -20.0);
        CHECK (share (spectrum, row.bandLowHz, row.bandHighHz) >= row.minShare);
        CHECK (strongestHz (spectrum) >= row.strongestLowHz);
        CHECK (strongestHz (spectrum) <= row.strongestHighHz);
        CHECK (lengthMs (samples) >= row.minMs);
        CHECK (lengthMs (samples) <= row.maxMs);
    }

    std::vector<NoteEvent> others;
    for (int note = 0; note < 128; ++note)
        if (std::find (drumNotes.begin(), drumNotes.end(), note) == drumNotes.end())
            others.push_back ({note * 100, note, 1.0f});
    CHECK (juce::exactlyEqual (peak (f.play (second, others).left), 0.0f));
}

TEST_CASE ("T-144 AC1 golden: the eight drums one after another", "[devices][drumsynth][golden]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto clip = call (d, "clip.createMidi", {{"trackId", f.track}, {"start", 0}, {"length", 4}}).at ("clip");
    json notes = json::array();
    for (std::size_t i = 0; i < numDrums; ++i)
        notes.push_back ({{"pitch", drumNotes[i]}, {"start", 0.5 * double (i)}, {"length", 0.1}, {"velocity", 110}});
    call (d, "notes.add", {{"clipId", clip.at ("id")}, {"notes", notes}});
    pumpMessageLoop (5);

    const auto stereoFile = f.testEngine.tempDir().file ("drums-stereo.wav");
    vibe::RenderOptions options;
    options.sampleRate = rate;
    options.blockSize = 512;
    options.bitDepth = 32;
    const auto result = vibe::renderToWav (*d.context().project(),
                                           {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (2.0)},
                                           stereoFile, options);
    INFO (result.error);
    REQUIRE (result.ok);

    juce::WavAudioFormat wav;
    const std::unique_ptr<juce::AudioFormatReader> reader (
        wav.createReaderFor (stereoFile.createInputStream().release(), true));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> stereo (2, static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&stereo, 0, stereo.getNumSamples(), 0, true, true));
    juce::AudioBuffer<float> mono (1, stereo.getNumSamples());
    mono.copyFrom (0, 0, stereo, 0, 0, stereo.getNumSamples());
    for (int i = 0; i < stereo.getNumSamples(); ++i)
        if (!juce::exactlyEqual (stereo.getSample (0, i), stereo.getSample (1, i)))
            FAIL ("the channels differ at sample " << i);

    const auto file = f.testEngine.tempDir().file ("drums-mono.wav");
    REQUIRE (vibe::test::writeWav (file, mono, rate, 16));
    const auto golden = vibe::test::compareWithGolden (file, "drumsynth-eight-drums-1bar-mono-16bit.wav");
    if (golden.updated)
        WARN (golden.message);
    INFO (golden.message);
    CHECK (golden.passed);
}

TEST_CASE ("T-144 AC2 the closed hi-hat cuts the open one within 10 ms", "[devices][drumsynth]")
{
    Fixture f;
    // The open hat only on the left, the closed one only on the right.
    f.set ("openHatPan", -100);
    f.set ("closedHatPan", 100);
    f.set ("openHatDecay", 3000);
    for (const int at : {4800, 5000, 9601})
    {
        const auto open = f.play (second, {{0, openHat, 1.0f}});
        const auto both = f.play (second, {{0, openHat, 1.0f}, {at, closedHat, 0.2f}});
        INFO ("closed hat at sample " << at);
        CHECK (juce::exactlyEqual (peak (open.right), 0.0f));
        CHECK (std::equal (open.left.begin(), open.left.begin() + at, both.left.begin()));
        CHECK (peak (open.left, at + 480) > 0.02f);
        CHECK (peak (both.left, at, at + 48) > 0.0f); // fades, no step
        CHECK (juce::exactlyEqual (peak (both.left, at + 480), 0.0f));
        CHECK (peak (both.right, at, at + 480) > 0.0f);
    }

    // Nothing else cuts it, and the open hat does not cut the closed one.
    const auto alone = f.play (second, {{0, openHat, 1.0f}}).left;
    for (const int note : {kick, snare, clap, lowTom, highTom, cymbal})
        f.set (drumNames[std::size_t (std::find (drumNotes.begin(), drumNotes.end(), note) - drumNotes.begin())] +
                   "Pan",
               100);
    CHECK (same (f.play (second, {{0, openHat, 1.0f},
                                  {4800, kick, 1.0f},
                                  {4800, snare, 1.0f},
                                  {4800, clap, 1.0f},
                                  {4800, lowTom, 1.0f},
                                  {4800, highTom, 1.0f},
                                  {4800, cymbal, 1.0f}})
                     .left,
                 alone));
    const auto closedAlone = f.play (4800, {{0, closedHat, 1.0f}}).right;
    CHECK (same (f.play (4800, {{0, closedHat, 1.0f}, {480, openHat, 1.0f}}).right, closedAlone));
}

TEST_CASE ("T-144 AC3 every parameter changes the render in the expected direction, undoes and survives save and open",
           "[commands][devices][drumsynth][undo]")
{
    struct Row
    {
        std::string parameter;
        int note;
        double low;
        double high;
        const char* what; ///< what rises from low to high
        std::function<double (const Stereo&)> measure;
        double minRise;
        double maxRise;
        std::vector<std::pair<std::string, double>> base{};
    };
    using Measure = std::function<double (const Stereo&)>;

    const Measure loudness = [] (const Stereo& s) { return db (rms (s.left)); };
    const Measure length = [] (const Stereo& s) { return std::log2 (lengthMs (s.left)); };
    const Measure brightness = [] (const Stereo& s) { return std::log2 (spectrumOf (s.left).centroidHz); };
    const Measure pitchOctaves = [] (const Stereo& s) { return std::log2 (strongestHz (spectrumOf (s.left))); };
    const Measure startBrightness = [] (const Stereo& s)
    { return std::log2 (spectrumOf (Samples (s.left.begin(), s.left.begin() + 2400)).centroidHz); };
    const auto above = [] (double hz) -> Measure
    { return [hz] (const Stereo& s) { return 10.0 * std::log10 (share (spectrumOf (s.left), hz, 24000)); }; };
    const Measure balance = [] (const Stereo& s) { return db (rms (s.right) / (rms (s.left) + 1e-9)); };
    const Measure crestRatio = [] (const Stereo& s) { return db (rms (s.left) / double (peak (s.left))); };
    /** Share of the metallic lines: how far the strongest line stands out of the mean spectrum above 5 kHz. */
    const Measure lines = [] (const Stereo& s)
    {
        const auto spectrum = spectrumOf (s.left);
        double highest = 0.0;
        double sum = 0.0;
        int count = 0;
        for (std::size_t i = 0; i < spectrum.powerSpectrum.size(); ++i)
        {
            const auto hz = double (i) * spectrum.binWidthHz;
            if (hz < 5000.0 || hz > 15000.0)
                continue;
            highest = std::max (highest, spectrum.powerSpectrum[i]);
            sum += spectrum.powerSpectrum[i];
            ++count;
        }
        return 10.0 * std::log10 (highest / (sum / count));
    };
    /** Time until 60 % of the energy, in ms: later the further the claps are apart. */
    const Measure energyMs = [] (const Stereo& s)
    {
        double total = 0.0;
        for (const auto x : s.left)
            total += double (x) * double (x);
        double sum = 0.0;
        std::size_t i = 0;
        for (; i < s.left.size() && sum < 0.6 * total; ++i)
            sum += double (s.left[i]) * double (s.left[i]);
        return 1000.0 * double (i) / rate;
    };

    std::vector<Row> rows{
        {"kickTune", kick, 40, 80, "pitch in octaves", pitchOctaves, 0.8, 1.2},
        {"kickSweep", kick, 0, 40, "brightness of the attack in octaves", startBrightness, 0.5, 5},
        {"kickPitchDecay", kick, 20, 400, "energy above 120 Hz in dB", above (120), 3, 40},
        {"kickDecay", kick, 100, 1600, "length in octaves", length, 2, 5},
        {"kickAttack", kick, 0, 100, "energy above 1 kHz in dB", above (1000), 6, 60},
        {"kickDrive", kick, 0, 100, "loudness relative to the peak in dB", crestRatio, 1, 10},
        {"snareTune", snare, 120, 360, "pitch in octaves", pitchOctaves, 1.3, 1.9},
        {"snareToneDecay", snare, 40, 800, "energy below 500 Hz in dB",
         [] (const Stereo& s) { return 10.0 * std::log10 (share (spectrumOf (s.left), 100, 500)); }, 2, 40},
        {"snareNoise", snare, 10, 90, "energy above 1 kHz in dB", above (1000), 6, 60},
        {"snareDecay", snare, 60, 1000, "length in octaves", length, 1, 5},
        {"snareBrightness", snare, 2000, 14000, "energy above 5 kHz in dB", above (5000), 6, 60},
        {"clapTone", clap, 700, 2800, "brightness in octaves", brightness, 1.0, 2.5},
        {"clapSpread", clap, 5, 25, "time until 60 % of the energy in ms", energyMs, 15, 80},
        {"clapDecay", clap, 60, 1000, "length in octaves", length, 1, 5},
    };
    for (const auto& [name, note, decayLow, decayHigh, toneLow, toneHigh] :
         {std::tuple{"closedHat", closedHat, 30.0, 500.0, 4000.0, 11000.0},
          {"openHat", openHat, 100.0, 1600.0, 4000.0, 11000.0},
          {"cymbal", cymbal, 400.0, 5000.0, 1500.0, 9000.0}})
    {
        const std::string drum (name);
        const auto& partials = drum == "cymbal" ? cymbalPartials : hatPartials;
        rows.push_back ({drum + "Tune",
                         note,
                         -12,
                         12,
                         "tuning of the partials in semitones",
                         [&partials] (const Stereo& s) { return tuneOf (s.left, partials); },
                         24,
                         24,
                         {{drum + "Metal", 100}, {drum + "Decay", 1000}}});
        rows.push_back ({drum + "Decay", note, decayLow, decayHigh, "length in octaves", length, 2, 5});
        rows.push_back ({drum + "Tone", note, toneLow, toneHigh, "brightness in octaves", brightness, 0.3, 3});
        rows.push_back ({drum + "Metal", note, 0, 100, "strongest line over the mean in dB", lines, 3, 40});
    }
    for (const auto& [name, note] : {std::pair{"lowTom", lowTom}, {"highTom", highTom}})
    {
        const std::string drum (name);
        rows.push_back ({drum + "Tune", note, 80, 320, "pitch in octaves", pitchOctaves, 1.8, 2.2});
        rows.push_back ({drum + "Sweep", note, 0, 24, "brightness of the attack in octaves", startBrightness, 0.3, 4});
        rows.push_back ({drum + "Decay", note, 100, 1600, "length in octaves", length, 2, 5});
        rows.push_back ({drum + "Attack", note, 0, 100, "energy above 1 kHz in dB", above (1000), 6, 60});
    }
    for (std::size_t i = 0; i < numDrums; ++i)
    {
        rows.push_back ({drumNames[i] + "Volume", drumNotes[i], -12, 0, "loudness in dB", loudness, 11.9, 12.1});
        rows.push_back ({drumNames[i] + "Pan", drumNotes[i], -100, 100, "right over left in dB", balance, 100, 1000});
    }

    Fixture f;
    auto& d = f.dispatcher;
    const auto defaults = f.parameters();
    std::map<std::string, int> tested;
    for (const auto& row : rows)
    {
        const auto play = [&] { return f.play (3 * second, {{0, row.note, 1.0f}}); };
        for (const auto& [parameter, value] : row.base)
            f.set (parameter, value);
        const auto before = play();
        f.set (row.parameter, row.low);
        const auto lowRender = play();
        const auto low = row.measure (lowRender);
        f.set (row.parameter, row.high);
        const auto high = row.measure (play());
        INFO (row.parameter << " " << row.low << " -> " << row.high << ": " << row.what << " " << low << " -> "
                            << high);
        CHECK (high - low >= row.minRise);
        CHECK (high - low <= row.maxRise);
        call (d, "edit.undo");
        CHECK (same (play(), lowRender));
        call (d, "edit.undo");
        CHECK (same (play(), before));
        for (std::size_t i = 0; i < row.base.size(); ++i)
            call (d, "edit.undo");
        ++tested[row.parameter];
    }
    CHECK (f.parameters() == defaults);
    for (const auto& parameter : defaults)
    {
        const auto id = parameter.at ("id").get<std::string>();
        INFO (id);
        CHECK (tested[id] == 1);
        // The ids are grouped by drum (the panel and T-141 rely on it).
        CHECK (std::count_if (drumNames.begin(), drumNames.end(),
                              [&id] (const std::string& drum) { return id.rfind (drum, 0) == 0; }) == 1);
    }

    // All parameters away from their defaults, saved and opened.
    for (const auto& parameter : defaults)
        call (d, "device.setParameter",
              {{"deviceId", f.device},
               {"parameterId", parameter.at ("id")},
               {"normalized", parameter.at ("normalized").get<double>() < 0.5 ? 0.6 : 0.4}});
    std::vector<NoteEvent> all;
    for (std::size_t i = 0; i < numDrums; ++i)
        all.push_back ({int (i) * 6000, drumNotes[i], 0.8f});
    const auto changed = f.parameters();
    for (std::size_t i = 0; i < defaults.size(); ++i)
        CHECK (changed[i].at ("value") != defaults[i].at ("value"));
    const auto rendered = f.play (2 * second, all);
    const auto file = f.testEngine.tempDir().file ("drums.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", file}});
    const auto version = call (d, "version.save", {{"name", "before"}}).at ("version").at ("id");
    call (d, "project.open", {{"path", file}});
    pumpMessageLoop();
    CHECK (f.parameters() == changed);
    CHECK (same (f.play (2 * second, all), rendered));

    f.set ("snareTune", 222);
    const auto changes = call (d, "version.diff", {{"from", version}, {"to", "current"}}).at ("changes");
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].at ("parameterId") == "snareTune");
}

TEST_CASE ("T-144 softer hits are quieter and duller", "[devices][drumsynth]")
{
    Fixture f;
    for (std::size_t i = 0; i < numDrums; ++i)
    {
        const auto hard = f.hit (drumNotes[i], 3.0, 1.0f);
        const auto middle = f.hit (drumNotes[i], 3.0, 64.0f / 127.0f);
        const auto soft = f.hit (drumNotes[i], 3.0, 1.0f / 127.0f);
        INFO (drumNames[i] << ": " << db (rms (middle) / rms (hard)) << " dB at 64, " << db (rms (soft) / rms (hard))
                           << " dB at 1; centroid " << spectrumOf (hard).centroidHz << " Hz, at 64 "
                           << spectrumOf (middle).centroidHz << " Hz");
        CHECK (db (rms (middle) / rms (hard)) < -7.0);
        CHECK (db (rms (middle) / rms (hard)) > -13.0);
        CHECK (peak (soft) > 0.0f);
        CHECK (db (rms (soft) / rms (hard)) < -50.0);
        CHECK (spectrumOf (middle).centroidHz < spectrumOf (hard).centroidHz);
    }
}

TEST_CASE ("T-144 a drum hit again while it sounds does not click", "[devices][drumsynth]")
{
    Fixture f;
    f.set ("kickAttack", 0); // smooth sounds, so that a step stands out
    f.set ("lowTomAttack", 0);
    f.set ("highTomAttack", 0);
    for (const auto& [note, decay] : {std::pair{kick, "kickDecay"}, {lowTom, "lowTomDecay"}, {highTom, "highTomDecay"}})
    {
        f.set (decay, 2000);
        const auto single = roughness (f.hit (note), 0, second);
        // A roll that gets as fast as one hit every ms: more than all slots of a drum.
        std::vector<NoteEvent> roll;
        for (int at = 0, step = 5000; at < second - 100; at += step, step = std::max (48, step * 9 / 10))
            roll.push_back ({at, note, roll.size() % 2 == 0 ? 1.0f : 0.6f});
        const auto rolled = f.play (second, roll);
        INFO ("note " << note << ": " << roll.size() << " hits, roughness " << roughness (rolled.left, 0, second)
                      << ", of one hit " << single);
        CHECK (roughness (rolled.left, 0, second) < 2.5 * single + 0.005);
        CHECK (peak (rolled.left) < 1.0f);
    }

    // The same note twice at the same moment is one hit, not a double one.
    const auto twice = f.play (second, {{100, kick, 1.0f}, {100, kick, 1.0f}});
    CHECK (juce::exactlyEqual (peak (twice.left), peak (f.play (second, {{100, kick, 1.0f}}).left)));
}

TEST_CASE ("T-144 all default drums together stay below full scale", "[devices][drumsynth]")
{
    Fixture f;
    // Every hit has another noise, so many hits: 24 times all drums at velocity 127 (the closed hat first, so the open
    // one is not cut), with full tails. Also at the other usual rates.
    for (const double sampleRate : {44100.0, 48000.0, 96000.0})
    {
        std::vector<NoteEvent> events;
        for (int i = 0; i < 24; ++i)
            for (const int note : {closedHat, kick, snare, clap, openHat, lowTom, highTom, cymbal})
                events.push_back ({int (i * 0.5 * sampleRate), note, 1.0f});
        PlayOptions options;
        options.sampleRate = sampleRate;
        const auto together = f.play (int (12.0 * sampleRate), events, options);
        INFO (sampleRate << " Hz: " << db (double (peak (together.left))) << " dBFS");
        CHECK (peak (together.left) < 1.0f);
        CHECK (peak (together.left) > 0.5f); // not needlessly quiet
    }
}

TEST_CASE ("T-144 the drums sound the same at every sample rate", "[devices][drumsynth]")
{
    Fixture f;
    for (std::size_t i = 0; i < numDrums; ++i)
    {
        std::vector<vibe::analysis::SpectrumStats> spectra;
        for (const double sampleRate : {48000.0, 44100.0, 96000.0})
        {
            PlayOptions options;
            options.sampleRate = sampleRate;
            // Several hits: the average evens out the noise.
            std::vector<NoteEvent> events;
            for (int hit = 0; hit < 8; ++hit)
                events.push_back ({int (hit * 0.5 * sampleRate), drumNotes[i], 1.0f});
            spectra.push_back (spectrumOf (f.play (int (4.0 * sampleRate), events, options).left, sampleRate));
        }
        for (std::size_t other = 1; other < spectra.size(); ++other)
        {
            for (std::size_t band = 0; band < spectra[0].bands.size(); ++band)
            {
                const auto& expected = spectra[0].bands[band];
                if (expected.relativeDb < -15.0)
                    continue;
                const auto difference = 10.0 * std::log10 (spectra[other].bands[band].power / expected.power);
                INFO (drumNames[i] << ", " << expected.name << ": " << difference << " dB");
                CHECK (std::abs (difference) < 1.5);
            }
        }
    }
}

TEST_CASE ("T-144 the metallic partials alias little", "[devices][drumsynth]")
{
    Fixture f;
    f.set ("openHatMetal", 100);
    f.set ("openHatDecay", 3000);
    f.set ("openHatTone", 5000);
    const auto samples = f.hit (openHat, 1.0);
    const auto spectrum = spectrumOf (Samples (samples.begin() + 4800, samples.end()), rate, false);
    // Every true line is an odd harmonic of one of the partials (DrumVoices.cpp).
    double lines = 0.0;
    double between = 0.0;
    for (std::size_t i = 0; i < spectrum.powerSpectrum.size(); ++i)
    {
        const auto hz = double (i) * spectrum.binWidthHz;
        if (hz < 5000.0 || hz > 16000.0)
            continue;
        bool harmonic = false;
        for (const double partial : hatPartials)
        {
            const auto number = 2.0 * std::round ((hz / partial - 1.0) / 2.0) + 1.0;
            harmonic = harmonic || std::abs (hz - number * partial) < 30.0;
        }
        (harmonic ? lines : between) += spectrum.powerSpectrum[i];
    }
    INFO ("energy between the lines: " << 10.0 * std::log10 (between / lines) << " dB");
    CHECK (10.0 * std::log10 (between / lines) < -24.0);
}

TEST_CASE ("T-144 drums ring out: note-offs and jumps do not cut them, all sound off and mute do",
           "[devices][drumsynth]")
{
    Fixture f;
    const auto alone = f.play (second, {{0, cymbal, 1.0f}});
    CHECK (same (f.play (second, {{0, cymbal, 1.0f}, {10, cymbal, 0.0f}}), alone));

    const auto allNotesOff = [] (int start, tracktion::MidiMessageArray& midi)
    {
        if (start == 5120)
            midi.isAllNotesOff = true;
    };
    PlayOptions jump; // a seek: Tracktion sets isAllNotesOff in the block after the jump
    jump.midi = allNotesOff;
    jump.playhead = [] (int s) { return (s < 5120 ? s + 48000 : s - 5120) / rate; };
    CHECK (same (f.play (second, {{0, cymbal, 1.0f}}, jump), alone));

    PlayOptions mute; // the same flag without a jump, also while stopped
    mute.midi = allNotesOff;
    CHECK (juce::exactlyEqual (peak (f.play (second, {{0, cymbal, 1.0f}}, mute).left, 5120 + 480), 0.0f));

    // A stop moves the playhead back by less than a block, however small the blocks are.
    PlayOptions stop;
    stop.blockSize = 32;
    stop.midi = allNotesOff;
    stop.playhead = [] (int s) { return (s < 5120 ? s : s - 16) / rate; };
    CHECK (same (f.play (second, {{0, cymbal, 1.0f}}, stop), alone));

    PlayOptions soundOff;
    soundOff.midi = [] (int start, tracktion::MidiMessageArray& midi)
    {
        if (start == 5120)
            midi.addMidiMessage (juce::MidiMessage::allSoundOff (10), 0.0, {});
    };
    const auto cut = f.play (second, {{0, cymbal, 1.0f}, {9600, kick, 1.0f}}, soundOff);
    CHECK (juce::exactlyEqual (peak (cut.left, 5120 + 480, 9600), 0.0f));
    CHECK (peak (cut.left, 9600) > 0.2f);
}

TEST_CASE ("T-144 drums do not come back after blocks without the plugin", "[devices][drumsynth]")
{
    Fixture f;
    // Not run from 5120 to 24000; a kick meanwhile is lost, one afterwards sounds.
    const auto resumedPeaks = [&f] (PlayOptions options)
    {
        options.runs = [] (int start) { return start < 5120 || start >= 24000; };
        const auto samples =
            f.play (second, {{0, cymbal, 1.0f}, {12000, kick, 1.0f}, {36000, kick, 1.0f}}, options).left;
        CHECK (peak (samples, 0, 5120) > 0.05f);
        CHECK (peak (samples, 36000) > 0.2f);
        return peak (samples, 5120, 36000);
    };
    PlayOptions bypass;
    CHECK (juce::exactlyEqual (resumedPeaks (bypass), 0.0f));

    PlayOptions muteAfterSeek; // the mute falls in the block of the jump, where all notes off is not heeded
    muteAfterSeek.midi = [] (int start, tracktion::MidiMessageArray& midi) { midi.isAllNotesOff = start == 4608; };
    muteAfterSeek.playhead = [] (int s) { return (s < 4608 ? s : s + 48000) / rate; };
    CHECK (juce::exactlyEqual (resumedPeaks (muteAfterSeek), 0.0f));

    PlayOptions smallBlocks; // the last block before the mute is shorter than the fade
    smallBlocks.blockSize = 128;
    smallBlocks.midi = [] (int start, tracktion::MidiMessageArray& midi) { midi.isAllNotesOff = start == 4992; };
    CHECK (juce::exactlyEqual (resumedPeaks (smallBlocks), 0.0f));
}

TEST_CASE ("T-144 drums end in silence within the reported tail", "[devices][drumsynth]")
{
    Fixture f;
    CHECK (std::abs (f.plugin().getTailLength() - 2.5) < 1e-6);
    std::vector<NoteEvent> events;
    for (const int note : drumNotes)
        events.push_back ({0, note, 1.0f});
    const auto tail = [&]
    {
        const auto end = int (f.plugin().getTailLength() * rate) + 2;
        CHECK (juce::exactlyEqual (peak (f.play (end + 4800, events).left, end), 0.0f));
    };
    tail();
    f.set ("cymbalDecay", 200);
    f.set ("clapDecay", 2000);
    f.set ("clapSpread", 30);
    CHECK (std::abs (f.plugin().getTailLength() - 2.09) < 1e-6);
    tail();
}

TEST_CASE ("T-144 renders repeat bit for bit, for every block size and whatever else plays", "[devices][drumsynth]")
{
    Fixture f;
    std::vector<NoteEvent> events;
    for (int i = 0; i < 40; ++i)
        events.push_back ({i * 1111, drumNotes[std::size_t (i * 5) % numDrums], 0.4f + 0.015f * float (i)});
    const auto first = f.play (second, events);
    CHECK (same (f.play (second, events), first));
    for (const int blockSize : {77, 2048})
    {
        PlayOptions options;
        options.blockSize = blockSize;
        CHECK (same (f.play (second, events, options), first));
    }

    // T-141: the snare alone equals the snare among other drums, so the drums can be split into layers.
    std::vector<NoteEvent> snares;
    std::copy_if (events.begin(), events.end(), std::back_inserter (snares),
                  [] (const NoteEvent& event) { return event.note == snare; });
    REQUIRE (snares.size() == 5);
    const auto snaresAlone = f.play (second, snares).left;
    for (const auto& name : drumNames)
        f.set (name + "Pan", name == "snare" ? -100 : 100);
    const auto separated = f.play (second, events).left;
    double difference = 0.0;
    for (std::size_t i = 0; i < separated.size(); ++i)
        difference =
            std::max (difference, std::abs (double (separated[i]) - std::sqrt (2.0) * double (snaresAlone[i])));
    CHECK (difference < 1.0e-6);

    // Two hits have different noise.
    const auto two = f.play (second, {{0, closedHat, 1.0f}, {24000, closedHat, 1.0f}}).right;
    CHECK_FALSE (std::equal (two.begin(), two.begin() + 2400, two.begin() + 24000));
}

TEST_CASE ("T-144 volume and pan change sounding drums without clicks, the rest from the next hit on",
           "[devices][drumsynth]")
{
    Fixture f;
    f.set ("lowTomDecay", 3000);
    f.set ("lowTomAttack", 0);
    const auto plain = f.hit (lowTom);
    const auto single = roughness (plain, 0, second);
    const auto changing = [&f] (const char* parameter, double from, double to)
    {
        PlayOptions options;
        options.blockSize = 480;
        options.beforeBlock = [&f, parameter, from, to] (int start)
        {
            if (start % 4800 == 0)
                f.set (parameter, start % 9600 == 0 ? from : to);
        };
        return f.play (second, {{0, lowTom, 1.0f}}, options).left;
    };
    for (const auto& [parameter, from, to] :
         {std::tuple{"lowTomVolume", 0.0, -60.0}, {"lowTomPan", 0.0, 100.0}, {"lowTomPan", -100.0, 100.0}})
    {
        const auto samples = changing (parameter, from, to);
        f.set (parameter, 0);
        INFO (parameter);
        CHECK_FALSE (same (samples, plain));
        CHECK (roughness (samples, 0, second) < 1.5 * single + 0.002);
    }
    for (const auto& [parameter, from, to] : {std::tuple{"lowTomTune", 90.0, 300.0}, {"lowTomDecay", 3000.0, 50.0}})
    {
        INFO (parameter);
        const auto samples = changing (parameter, from, to);
        CHECK (same (samples, plain));
        f.set (parameter, from);
    }
}

TEST_CASE ("T-144 automation reaches the drums", "[devices][drumsynth][automation]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto clip = call (d, "clip.createMidi", {{"trackId", f.track}, {"start", 0}, {"length", 4}}).at ("clip");
    json notes = json::array();
    for (const double beat : {0.0, 2.0})
        notes.push_back ({{"pitch", kick}, {"start", beat}, {"length", 0.25}, {"velocity", 127}});
    call (d, "notes.add", {{"clipId", clip.at ("id")}, {"notes", notes}});
    call (d, "automation.setPoints",
          {{"trackId", f.track},
           {"target", "device:" + f.device + ":kickTune"},
           {"points",
            json::array (
                {{{"beat", 0}, {"value", 0.0}}, {{"beat", 1.5}, {"value", 0.0}}, {{"beat", 1.51}, {"value", 1.0}}})}});
    pumpMessageLoop (5);
    const auto file = f.testEngine.tempDir().file ("automated.wav");
    vibe::RenderOptions options;
    options.sampleRate = rate;
    options.bitDepth = 32;
    REQUIRE (vibe::renderToWav (*d.context().project(),
                                {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (2.0)}, file, options)
                 .ok);
    juce::WavAudioFormat wav;
    const std::unique_ptr<juce::AudioFormatReader> reader (
        wav.createReaderFor (file.createInputStream().release(), true));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> buffer (2, 2 * second);
    REQUIRE (reader->read (&buffer, 0, 2 * second, 0, true, true));
    const auto part = [&buffer] (int from)
    { return Samples (buffer.getReadPointer (0) + from, buffer.getReadPointer (0) + from + second); };
    CHECK (std::abs (strongestHz (spectrumOf (part (0))) - 30.0) < 10.0);
    CHECK (std::abs (strongestHz (spectrumOf (part (second))) - 120.0) < 15.0);
}

TEST_CASE ("T-144 the drum synth stays stable at extreme settings", "[devices][drumsynth]")
{
    Fixture f;
    std::mt19937 random (144);
    const auto parameters = f.parameters();
    for (const double sampleRate : {22050.0, 48000.0, 192000.0})
    {
        std::vector<NoteEvent> events;
        for (int i = 0; i < 64; ++i)
            events.push_back ({i * 700, drumNotes[std::size_t (random() % numDrums)], 1.0f});
        PlayOptions options;
        options.sampleRate = sampleRate;
        options.beforeBlock = [&] (int)
        {
            for (int i = 0; i < 5; ++i)
            {
                const auto& parameter = parameters[random() % parameters.size()];
                f.set (parameter.at ("id"), parameter.at (random() % 2 == 0 ? "minValue" : "maxValue").get<double>());
            }
        };
        const auto samples = f.play (60000, events, options).left;
        CHECK (std::all_of (samples.begin(), samples.end(), [] (float x) { return std::isfinite (x); }));
        INFO (sampleRate << " Hz: peak " << peak (samples));
        CHECK (peak (samples) > 0.05f);
        CHECK (peak (samples) < 12.0f); // eight drums at +6 dB, hard to one side
    }
}

TEST_CASE ("T-144 drumSynth.getWaveform draws a drum with its parameters without disturbing playback",
           "[commands][devices][drumsynth]")
{
    Fixture f;
    auto& d = f.dispatcher;
    f.set ("snareVolume", -6);
    f.set ("snarePan", 50); // not in the picture
    for (std::size_t i = 0; i < numDrums; ++i)
    {
        f.set (drumNames[i] + "Pan", 0);
        const auto played = f.hit (drumNotes[i], 3.0);
        for (const int points : {1, 100, 2048})
        {
            const auto shape = f.waveform (drumNames[i], points);
            INFO (drumNames[i] << ", " << points << " points");
            CHECK (shape.at ("drum") == drumNames[i]);
            CHECK (shape.at ("note") == drumNotes[i]);
            const auto lows = shape.at ("min").get<std::vector<double>>();
            const auto highs = shape.at ("max").get<std::vector<double>>();
            REQUIRE (lows.size() == std::size_t (points));
            REQUIRE (highs.size() == std::size_t (points));
            // It is the first hit of the drum as it plays.
            const auto length = std::int64_t (std::llround (shape.at ("lengthMs").get<double>() * rate / 1000.0));
            CHECK (juce::exactlyEqual (peak (played, int (length)), 0.0f));
            double largest = 0.0;
            for (std::int64_t point = 0; point < points; ++point)
            {
                const auto from = played.begin() + point * length / points;
                const auto to = played.begin() + (point + 1) * length / points;
                const auto [low, high] = std::minmax_element (from, to);
                largest = std::max ({largest, std::abs (double (*low) - lows[std::size_t (point)]),
                                     std::abs (double (*high) - highs[std::size_t (point)])});
            }
            CHECK (largest < 1.0e-6);
        }
    }

    const auto before = f.waveform ("kick");
    CHECK (before.at ("min").size() == 256);
    f.set ("kickDecay", 1100);
    CHECK (f.waveform ("kick").at ("lengthMs").get<double>() > 1.9 * before.at ("lengthMs").get<double>());
    f.set ("snareTune", 300);
    call (d, "edit.undo");
    call (d, "edit.undo");
    CHECK (f.waveform ("kick") == before);

    // Asking while the drums play changes nothing.
    const std::vector<NoteEvent> events{{0, snare, 1.0f}, {5000, snare, 0.7f}, {9000, cymbal, 1.0f}};
    const auto undisturbed = f.play (second, events);
    PlayOptions asking;
    asking.beforeBlock = [&f] (int start)
    {
        if (start % 5120 == 0)
            f.waveform ("snare");
    };
    CHECK (same (f.play (second, events, asking), undisturbed));
    CHECK_FALSE (d.isMutating ("drumSynth.getWaveform"));

    const auto errorOf = [&d] (const json& params)
    {
        const auto result = d.dispatch ("drumSynth.getWaveform", params);
        REQUIRE_FALSE (result.ok());
        return result.toJson().dump();
    };
    const auto synthTrack = call (d, "track.create", {{"kind", "midi"}}).at ("track").at ("id");
    const auto synth = call (d, "device.addInstrument", {{"trackId", synthTrack}}).at ("device").at ("id");
    CHECK (errorOf ({{"deviceId", synth}, {"drum", "kick"}}).find ("params.deviceId") != std::string::npos);
    CHECK (errorOf ({{"deviceId", "nope"}, {"drum", "kick"}}).find ("device_not_found") != std::string::npos);
    CHECK (errorOf ({{"deviceId", f.device}, {"drum", "gong"}}).find ("drum") != std::string::npos);
    CHECK (errorOf ({{"deviceId", f.device}, {"drum", "kick"}, {"points", 2049}}).find ("points") != std::string::npos);
}

TEST_CASE ("T-169 the drum synth notes its hits only while they are watched, and changes no sound by it",
           "[devices][drumsynth][live]")
{
    Fixture f;
    auto& synth = f.plugin();
    const std::vector<NoteEvent> events{
        {0, kick, 0.5f}, {700, kick, 0.8f}, {900, kick, 0.2f}, {1000, closedHat, 1.0f}, {1500, 60, 1.0f}};
    const auto unwatched = f.play (4000, events);
    CHECK (synth.takeHits() == BuiltinDrumSynthPlugin::Hits{});

    synth.watchHits (true);
    CHECK (f.play (4000, events) == unwatched); // play() checks that nothing is allocated
    auto hits = synth.takeHits();
    CHECK (std::abs (hits[std::size_t (Drum::kick)] - 0.8f) < 0.005f); // the strongest
    CHECK (std::abs (hits[std::size_t (Drum::closedHat)] - 1.0f) < 0.005f);
    CHECK (std::count_if (hits.begin(), hits.end(), [] (float hit) { return hit > 0.0f; }) == 2);
    CHECK (synth.takeHits() == BuiltinDrumSynthPlugin::Hits{}); // once only

    f.play (1000, events);
    synth.watchHits (true); // already on: keeps what was noted
    CHECK (synth.takeHits()[std::size_t (Drum::kick)] > 0.0f);
    f.play (1000, events);
    synth.watchHits (false);
    CHECK (synth.takeHits() == BuiltinDrumSynthPlugin::Hits{});

    // An offline render is not live.
    synth.watchHits (true);
    const auto clip = call (f.dispatcher, "clip.createMidi", {{"trackId", f.track}, {"start", 0}, {"length", 4}})
                          .at ("clip")
                          .at ("id");
    call (f.dispatcher, "notes.add",
          {{"clipId", clip}, {"notes", {{{"pitch", kick}, {"start", 0}, {"length", 1}, {"velocity", 100}}}}});
    call (f.dispatcher, "project.render",
          {{"path", f.testEngine.tempDir().file ("live.wav").getFullPathName().toStdString()}});
    CHECK (f.plugin().takeHits() == BuiltinDrumSynthPlugin::Hits{});
}

//==============================================================================
// T-145: the kits (DrumSynthKits.cpp), the drum pattern of analysis.audition and its description of the drums.

namespace
{
/** Pitch of kick and toms or spectral centre of the other drums, length and peak of every drum. */
std::vector<vibe::analysis::DrumMeasurement> measureKit (BuiltinDrumSynthPlugin& plugin)
{
    std::vector<vibe::analysis::DrumMeasurement> result;
    for (std::size_t i = 0; i < numDrums; ++i)
    {
        const auto drum = static_cast<Drum> (i);
        const bool tonal = drum == Drum::kick || drum == Drum::lowTom || drum == Drum::highTom;
        result.push_back (vibe::analysis::measureDrumHit (plugin.renderHit (drum),
                                                          BuiltinDrumSynthPlugin::renderHitSampleRate, tonal));
    }
    return result;
}

/** Same drum, clearly another sound: 20 % in pitch or spectral centre, or 40 % in length. */
bool clearlyDifferent (const vibe::analysis::DrumMeasurement& a, const vibe::analysis::DrumMeasurement& b)
{
    return std::max (a.frequencyHz / b.frequencyHz, b.frequencyHz / a.frequencyHz) >= 1.2 ||
           std::max (a.lengthMs / b.lengthMs, b.lengthMs / a.lengthMs) >= 1.4;
}

json listKits (Fixture& f)
{
    return call (f.dispatcher, "device.listPresets", {{"deviceId", f.device}}).at ("presets");
}
void loadKit (Fixture& f, const json& kit)
{
    call (f.dispatcher, "device.loadPreset", {{"deviceId", f.device}, {"presetId", kit.at ("id")}});
}
} // namespace

TEST_CASE ("T-145 AC1 the kits are listed, load as one undo step and survive save and open",
           "[commands][devices][presets][drumsynth][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto defaults = f.parameters();
    const auto kits = listKits (f);
    REQUIRE (kits.size() >= 6); // the initial sound and at least five kits
    CHECK (kits[0].at ("name").get<std::string>() == "Init");

    std::vector<json> sounds;
    for (std::size_t i = 0; i < kits.size(); ++i)
    {
        INFO (kits[i].dump());
        CHECK (kits[i].at ("id").get<std::string>() == "program:" + std::to_string (i));
        CHECK (kits[i].at ("kind").get<std::string>() == "program");
        f.set ("clapPan", -77); // a kit sets every parameter
        f.set ("kickVolume", -20);
        const auto before = f.parameters();
        loadKit (f, kits[i]);
        const auto after = f.parameters();
        CHECK (std::find (sounds.begin(), sounds.end(), after) == sounds.end());
        sounds.push_back (after);
        call (d, "edit.undo"); // one step
        CHECK (f.parameters() == before);
        call (d, "edit.redo");
        CHECK (f.parameters() == after);
    }
    CHECK (sounds.front() == defaults);

    const auto file = f.testEngine.tempDir().file ("kit.vibe").getFullPathName().toStdString();
    call (d, "project.save", {{"path", file}});
    call (d, "project.open", {{"path", file}});
    pumpMessageLoop();
    CHECK (f.parameters() == sounds.back());
}

TEST_CASE ("T-145 AC1 no kit clips at velocity 127 with all drums at once", "[devices][presets][drumsynth]")
{
    Fixture f;
    // As for the default sound (T-144): many hits, because every hit has another noise.
    for (const auto& kit : listKits (f))
    {
        loadKit (f, kit);
        for (const double sampleRate : {44100.0, 48000.0, 96000.0})
        {
            std::vector<NoteEvent> events;
            for (int i = 0; i < 24; ++i)
                for (const int note : {closedHat, kick, snare, clap, openHat, lowTom, highTom, cymbal})
                    events.push_back ({int (i * 0.5 * sampleRate), note, 1.0f});
            PlayOptions options;
            options.sampleRate = sampleRate;
            const auto together = f.play (int (12.0 * sampleRate), events, options);
            const auto highest = std::max (peak (together.left), peak (together.right));
            INFO (kit.at ("name") << ", " << sampleRate << " Hz: " << db (double (highest)) << " dBFS");
            CHECK (highest < 1.0f);
            CHECK (highest > 0.5f); // not needlessly quiet
        }
    }
}

TEST_CASE ("T-145 AC1 no kit clips at velocity 127 with all drums up to 30 ms apart", "[devices][presets][drumsynth]")
{
    // The drums are only added up (BuiltinDrumSynth.h), so hits recorded one drum at a time can be mixed with thousands
    // of different offsets.
    constexpr int numHits = 8; // each has another noise
    constexpr int spacing = 9600;
    constexpr int window = 2880; // 60 ms: the highest peaks are at the start
    constexpr int maxOffset = 1440;
    Fixture f;
    const auto kits = listKits (f);
    for (std::size_t k = 1; k < kits.size(); ++k) // "Init" is the default sound of T-144 and goes over
    {
        loadKit (f, kits[k]);
        std::vector<Stereo> drums;
        for (const int note : drumNotes)
        {
            std::vector<NoteEvent> events;
            for (int i = 0; i < numHits; ++i)
                events.push_back ({i * spacing, note, 1.0f});
            drums.push_back (f.play (numHits * spacing, events));
        }

        std::mt19937 random (145);
        float highest = 0.0f;
        for (int trial = 0; trial < 2000; ++trial)
        {
            Samples left (window + maxOffset, 0.0f);
            Samples right (window + maxOffset, 0.0f);
            for (const auto& drum : drums)
            {
                const auto from = std::size_t (random() % numHits) * spacing;
                const auto offset = std::size_t (random() % maxOffset);
                const auto add = [from, offset] (Samples& mix, const Samples& hits)
                {
                    const auto* source = hits.data() + from;
                    auto* target = mix.data() + offset;
                    for (int i = 0; i < window; ++i)
                        target[i] += source[i];
                };
                add (left, drum.left);
                add (right, drum.right);
            }
            highest = std::max ({highest, peak (left), peak (right)});
        }
        INFO (kits[k].at ("name") << ": " << db (double (highest)) << " dBFS");
        CHECK (highest < 1.0f);
    }
}

TEST_CASE ("T-145 the kick of every kit follows the velocity, and Hard Industrial's is driven hardest",
           "[devices][presets][drumsynth]")
{
    Fixture f;
    std::map<std::string, double> drive;
    for (const auto& kit : listKits (f))
    {
        loadKit (f, kit);
        const auto name = kit.at ("name").get<std::string>();
        const auto fall = db (double (peak (f.hit (kick)))) - db (double (peak (f.hit (kick, 1.0, 50.0f / 127.0f))));
        INFO (name << ": velocity 50 peaks " << fall << " dB below 127");
        CHECK (fall >= 6.0);
        for (const auto& parameter : f.parameters())
            if (parameter.at ("id").get<std::string>() == "kickDrive")
                drive[name] = parameter.at ("value").get<double>();
    }
    for (const auto& [name, value] : drive)
        if (name != "Hard Industrial")
            CHECK (value < drive.at ("Hard Industrial"));
}

TEST_CASE ("T-145 a hit needs only the values of the parameters, so another thread can render it",
           "[devices][drumsynth]")
{
    Fixture f;
    loadKit (f, listKits (f).back());
    const auto values = f.plugin().setValues();
    auto worker =
        std::async (std::launch::async,
                    [&values]
                    {
                        std::vector<Samples> hits;
                        for (std::size_t i = 0; i < numDrums; ++i)
                            hits.push_back (BuiltinDrumSynthPlugin::renderHit (static_cast<Drum> (i), values));
                        return hits;
                    });
    const auto hits = worker.get();
    for (std::size_t i = 0; i < numDrums; ++i)
    {
        INFO (drumNames[i]);
        CHECK (peak (hits[i]) > 0.0f);
        CHECK (same (hits[i], f.plugin().renderHit (static_cast<Drum> (i))));
    }
}

TEST_CASE ("T-145 the kits only name parameters of the drum synth, once and within their range",
           "[devices][presets][drumsynth]")
{
    Fixture f;
    const auto parameters = f.parameters();
    for (const auto& kit : vibe::model::drumSynthPresets())
    {
        std::map<std::string, int> named;
        for (const auto& value : kit.values)
        {
            const std::string id (value.parameterId);
            INFO (kit.name << ": " << id);
            CHECK (++named[id] == 1);
            const auto it = std::find_if (parameters.begin(), parameters.end(),
                                          [&id] (const json& p) { return p.at ("id").get<std::string>() == id; });
            REQUIRE (it != parameters.end());
            CHECK (value.value >= it->at ("minValue").get<double>());
            CHECK (value.value <= it->at ("maxValue").get<double>());
        }
    }
}

TEST_CASE ("T-145 AC2 the audition of each kit describes it, and the kits differ clearly",
           "[commands][analysis][audition][presets][drumsynth]")
{
    Fixture f;
    const auto kits = listKits (f);
    std::vector<std::vector<vibe::analysis::DrumMeasurement>> measured;
    std::vector<std::string> descriptions;
    std::vector<double> loudness;
    for (const auto& kit : kits)
    {
        loadKit (f, kit);
        measured.push_back (measureKit (f.plugin()));
        const auto result =
            call (f.dispatcher, "analysis.audition", {{"pluginId", "drumSynth"}, {"presetId", kit.at ("id")}});
        const auto description = result.at ("description").get<std::string>();
        INFO (kit.at ("name") << ": " << description);
        CHECK (description.starts_with ("Integrated loudness "));
        for (const auto* drum :
             {"kick ", "snare ", "clap ", "closed hat ", "open hat ", "low tom ", "high tom ", "cymbal "})
            CHECK (description.find (drum) != std::string::npos);
        CHECK (description.find ("silent") == std::string::npos);
        CHECK (std::find (descriptions.begin(), descriptions.end(), description) == descriptions.end());
        descriptions.push_back (description);
        loudness.push_back (result.at ("levels").at ("integratedLufs").get<double>());
        CHECK (result.at ("levels").at ("truePeakDb").get<double>() < -3.0);
    }

    // The kits are equally loud, so an agent compares the sound and not the level. "Init" is louder: it has less
    // headroom than the kits (see the test with the drums up to 30 ms apart).
    const auto [quietest, loudest] = std::minmax_element (loudness.begin() + 1, loudness.end());
    INFO ("integrated loudness " << *quietest << " to " << *loudest << " LUFS, Init " << loudness.front());
    CHECK (*loudest - *quietest < 1.0);
    CHECK (std::abs (loudness.front() - *quietest) < 3.0);

    // Every two kits: most of the drums differ. (Without "Init", the neutral start for an own kit.)
    for (std::size_t a = 1; a < kits.size(); ++a)
        for (std::size_t b = a + 1; b < kits.size(); ++b)
        {
            int different = 0;
            for (std::size_t drum = 0; drum < numDrums; ++drum)
                different += clearlyDifferent (measured[a][drum], measured[b][drum]) ? 1 : 0;
            INFO (kits[a].at ("name") << " and " << kits[b].at ("name") << ": " << different << " drums differ");
            CHECK (different >= 4);
        }
}

TEST_CASE ("T-145 each kit has the character its name says", "[devices][presets][drumsynth]")
{
    Fixture f;
    std::map<std::string, std::vector<vibe::analysis::DrumMeasurement>> kits;
    for (const auto& kit : listKits (f))
    {
        loadKit (f, kit);
        kits[kit.at ("name").get<std::string>()] = measureKit (f.plugin());
    }
    const auto drum = [&kits] (const char* kit, Drum which)
    { return kits.at (kit).at (static_cast<std::size_t> (which)); };

    // The measured pitch is the pitch the sweep ends on.
    CHECK (std::abs (drum ("Analog Boom", Drum::kick).frequencyHz - 49.0) < 3.0);
    CHECK (std::abs (drum ("Analog Punch", Drum::kick).frequencyHz - 52.0) < 4.0);
    CHECK (std::abs (drum ("Acoustic Studio", Drum::kick).frequencyHz - 62.0) < 4.0);

    for (const auto& [name, kit] : kits)
    {
        INFO (name);
        const auto is = [&name = name] (const char* other) { return name == other; };
        const auto at = [&kit = kit] (Drum which) { return kit.at (static_cast<std::size_t> (which)); };
        // The longest kick, the longest cymbal, the shortest drums, the darkest hats and snare, the brightest snare.
        if (!is ("Analog Boom"))
            CHECK (at (Drum::kick).lengthMs < 0.85 * drum ("Analog Boom", Drum::kick).lengthMs);
        if (!is ("Acoustic Studio"))
            CHECK (at (Drum::cymbal).lengthMs < 0.85 * drum ("Acoustic Studio", Drum::cymbal).lengthMs);
        if (!is ("Tight Minimal"))
            for (const auto which : {Drum::snare, Drum::clap, Drum::openHat, Drum::cymbal})
                CHECK (at (which).lengthMs > 1.2 * drum ("Tight Minimal", which).lengthMs);
        if (!is ("Lo-Fi Dust"))
            for (const auto which : {Drum::snare, Drum::closedHat, Drum::openHat, Drum::cymbal})
                CHECK (at (which).frequencyHz > 1.4 * drum ("Lo-Fi Dust", which).frequencyHz);
        if (!is ("Hard Industrial"))
            CHECK (at (Drum::snare).frequencyHz < 0.85 * drum ("Hard Industrial", Drum::snare).frequencyHz);
    }
}

TEST_CASE ("T-145 the drum pattern rests first, plays all eight drums and keeps the first attack",
           "[commands][analysis][audition][drumsynth]")
{
    const auto& pattern = vibe::analysis::auditionDrumPattern();
    std::map<std::int64_t, int> hits;
    double first = 1000.0;
    for (const auto& note : pattern)
    {
        ++hits[note.pitch];
        first = std::min (first, note.start);
    }
    CHECK (juce::exactlyEqual (first, vibe::analysis::auditionDrumRestBeats));
    CHECK (hits.size() == numDrums);
    for (const int note : drumNotes)
        CHECK (hits[note] >= 1);
    CHECK (juce::exactlyEqual (vibe::analysis::phraseEndBeats (pattern), 8.5));
    CHECK (&vibe::analysis::auditionNotesFor ("drumSynth") == &pattern);
    for (const auto* other : {"synth", "sampler", "vst3:1a2b3c4d"})
        CHECK (&vibe::analysis::auditionNotesFor (other) == &vibe::analysis::auditionReferencePhrase());

    Fixture f;
    const auto audition = [&f] (const json& notes)
    {
        json params = {{"pluginId", "drumSynth"}};
        if (!notes.is_null())
            params["phrase"] = notes;
        return call (f.dispatcher, "analysis.audition", params);
    };
    CHECK (std::abs (audition (nullptr).at ("durationSeconds").get<double>() - 6.25) < 1.0e-9);

    // A snare is loudest in its first milliseconds: after the rest it keeps its full peak.
    const auto peakAt = [&audition] (double beat)
    {
        const auto notes = json::array ({{{"pitch", snare}, {"start", beat}, {"length", 0.5}, {"velocity", 127}}});
        return audition (notes).at ("levels").at ("samplePeakDb").get<double>();
    };
    const auto full = db (double (peak (f.plugin().renderHit (Drum::snare))));
    CHECK (std::abs (peakAt (vibe::analysis::auditionDrumRestBeats) - full) < 0.1);
}

TEST_CASE ("T-145 the drum synth's description measures every drum", "[analysis][audition][drumsynth]")
{
    // A decaying 100 Hz sine: exp (-t / 50 ms) has 1 % of its energy left after 50 ms * ln (100) / 2 = 115 ms.
    Samples sine;
    for (int i = 0; i < second; ++i)
        sine.push_back (float (0.5 * std::exp (-i / (0.05 * rate)) *
                               std::sin (2.0 * juce::MathConstants<double>::pi * 100.0 * i / rate)));
    const auto measured = vibe::analysis::measureDrumHit (sine, rate, true);
    CHECK (std::abs (measured.frequencyHz - 100.0) < 1.0);
    CHECK (std::abs (measured.lengthMs - 115.0) < 3.0);
    CHECK (std::abs (measured.peakDb - db (0.5 * std::exp (-0.05))) < 0.3);

    std::vector<Samples> hits (numDrums, sine);
    hits[1] = Samples (100, 0.0f);
    hits[2].clear();
    const auto text = vibe::analysis::describeDrumKit (hits, rate);
    INFO (text);
    CHECK (text.find ("): kick 100 Hz, 11") != std::string::npos);
    CHECK (text.find ("; snare silent; clap silent; closed hat ") != std::string::npos);
    CHECK (text.ends_with (" dBFS."));
}
