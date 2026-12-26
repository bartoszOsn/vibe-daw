// T-134: warp markers (clip.setWarpMarkers, clip.removeWarpMarkers, clip.getWarpMarkers) and the hits of a recording
// (analysis.detectTransients); docs/decisions/T-134.md.
// AC1: a hit that is 80 ms late lands on the grid within 5 ms, hits outside the neighbouring markers do not move.
// AC2: the hits of generated drum loops are found within 5 ms.
// AC3: markers cannot cross, undo in one step, survive save and open.
// Sound that goes on at a marker (ADR T-134-3): "steady tones ...".
// AC4: a drifting recording of 4:43 is put on the grid with one query and one call; every hit within 10 ms, one undo
//      step (through the MCP server: mcp-server/test/warpMarkers.integration.test.ts).
// Also: markers with tempo changes, clip.setWarp, the other clip commands, peaks, pitch, version.diff and playback
// before
//      the audio is ready. RpcServerTests.cpp: other clients' commands during a detection.

#include "support/AudioFixtures.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/TimeMap.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/StretchedAudio.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "tracktion_WarpedPlayback.h" // cmake/patches

using Catch::Approx;
using nlohmann::json;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double rate = 48000.0;
constexpr double twoPi = juce::MathConstants<double>::twoPi;

enum class Drum
{
    kick,
    snare,
    hat,
};

class Drummer
{
public:
    explicit Drummer (double seconds, double sampleRate = rate, int channels = 1)
        : fileRate (sampleRate)
        , buffer (channels, static_cast<int> (std::llround (seconds * sampleRate)))
    {
        buffer.clear();
    }

    double random() { return randomNumbers.nextDouble() * 2.0 - 1.0; } ///< -1 to 1

    void play (double seconds, Drum drum, double gain = 1.0)
    {
        hits.push_back (seconds);
        const auto start = static_cast<int> (std::llround (seconds * fileRate));
        const auto length = static_cast<int> (fileRate * (drum == Drum::hat ? 0.05 : 0.25));
        double phase = 0.9;
        for (int i = 0; i < length && start + i < buffer.getNumSamples(); ++i)
        {
            const auto t = i / fileRate;
            double value = 0.0;
            if (drum == Drum::kick)
            {
                phase += twoPi * (50.0 + 150.0 * std::exp (-40.0 * t)) / fileRate;
                value = 0.8 * std::sin (phase) * std::exp (-18.0 * t);
            }
            else if (drum == Drum::snare)
                value = (0.35 * random() + 0.25 * std::sin (0.9 + 1194.0 * t)) * std::exp (-28.0 * t);
            else
                value = 0.25 * random() * std::exp (-120.0 * t);
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.addSample (ch, start + i, static_cast<float> (0.8 * gain * value));
        }
    }

    const double fileRate;
    juce::AudioBuffer<float> buffer;
    std::vector<double> hits;

private:
    juce::Random randomNumbers{134};
};

/** `beats` beats at 120 BPM, a kick or a snare on each and a hi-hat between; the hit on beat 5 is `late` seconds late.
 */
juce::AudioBuffer<float> loopWithLateHit (int beats, double late)
{
    Drummer drummer (beats * 0.5);
    for (int beat = 0; beat < beats; ++beat)
    {
        drummer.play (beat * 0.5 + (beat == 5 ? late : 0.0), beat % 2 == 0 ? Drum::kick : Drum::snare);
        drummer.play (beat * 0.5 + 0.25, Drum::hat);
    }
    return std::move (drummer.buffer);
}

/** Eighths by hand around `bpm`: the tempo swings by +-3 %, and every hit is up to 8 ms off. hits[i] belongs on eighth
    i. */
Drummer driftingRecording (double seconds, double bpm)
{
    Drummer drummer (seconds);
    double time = 0.4;
    for (int eighth = 0; time < seconds - 0.4; ++eighth)
    {
        drummer.play (time + 0.008 * drummer.random(),
                      eighth % 2 == 1   ? Drum::hat
                      : eighth % 4 == 0 ? Drum::kick
                                        : Drum::snare,
                      1.0 + 0.2 * drummer.random());
        time += 30.0 / (bpm * (1.0 + 0.03 * std::sin (twoPi * time / 97.0)));
    }
    return drummer;
}

/** Time of the hit near `seconds` (+-30 ms): the first sample step above 35 % of the largest one there; -1 if none. */
double hitTime (const juce::AudioBuffer<float>& buffer, double seconds)
{
    const auto* data = buffer.getReadPointer (0);
    const auto from = std::max (1, static_cast<int> ((seconds - 0.03) * rate));
    const auto to = std::min (buffer.getNumSamples(), static_cast<int> ((seconds + 0.03) * rate));
    float largest = 0.0f;
    for (int i = from; i < to; ++i)
        largest = std::max (largest, std::abs (data[i] - data[i - 1]));
    if (largest < 0.01f)
        return -1.0;
    for (int i = from; i < to; ++i)
        if (std::abs (data[i] - data[i - 1]) > 0.35f * largest)
            return i / rate;
    return -1.0;
}

float largestDifference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, double from, double to)
{
    float largest = 0.0f;
    for (int i = static_cast<int> (from * rate); i < static_cast<int> (to * rate); ++i)
        largest = std::max (largest, std::abs (a.getSample (0, i) - b.getSample (0, i)));
    return largest;
}

json marker (double sourceTime)
{
    return {{"sourceTime", sourceTime}};
}

json marker (double sourceTime, double beat)
{
    return {{"sourceTime", sourceTime}, {"beat", beat}};
}

/** An array, also of one marker (json{x} is a copy of x). */
json list (std::initializer_list<json> markers)
{
    auto array = json::array();
    for (const auto& item : markers)
        array.push_back (item);
    return array;
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;

    explicit Fixture (double tempo = 120.0, vibe::AudioDeviceMode device = vibe::AudioDeviceMode::none)
        : testEngine (device)
    {
        run ("project.new", {{"tempoBpm", tempo}});
        track = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump().substr (0, 1000) << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    /** The command must fail and change nothing. */
    void fails (std::string_view method, const json& params, const std::string& path,
                ErrorCode code = ErrorCode::invalidParams)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump().substr (0, 1000) << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        if (!path.empty())
            CHECK (result.error().data.at ("path") == path);
        CHECK (snapshot() == before);
        CHECK (undoSteps() == steps);
    }

    /** The command is one undo step; undo and redo restore everything. */
    json undoable (std::string_view method, const json& params)
    {
        const auto before = snapshot();
        const auto steps = undoSteps();
        auto result = run (method, params);
        const auto after = snapshot();
        CHECK (after != before);
        CHECK (undoSteps() == steps + 1);
        run ("edit.undo");
        CHECK (snapshot() == before);
        run ("edit.redo");
        CHECK (snapshot() == after);
        return result;
    }

    std::string audioClip (double start, const juce::AudioBuffer<float>& buffer, const char* name = "source.wav")
    {
        const auto file = testEngine.tempDir().file (name);
        REQUIRE (vibe::test::writeWav (file, buffer, rate, 24));
        return run ("clip.importAudio",
                    {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", start}})
            .at ("clip")
            .at ("id")
            .get<std::string>();
    }

    json setMarkers (const std::string& clip, const json& markers)
    {
        return undoable ("clip.setWarpMarkers", {{"clipId", clip}, {"markers", markers}}).at ("clip");
    }

    json markersOf (const std::string& clip) { return run ("clip.getWarpMarkers", {{"clipId", clip}}).at ("markers"); }

    json clip (const std::string& id)
    {
        const auto tracks = run ("project.get").at ("tracks");
        for (const auto& t : tracks)
            for (const auto& c : t.at ("clips"))
                if (c.at ("id") == id)
                    return c;
        FAIL ("clip not found");
        return {};
    }

    /** Everything but the state of the stretched audio, which depends on time. */
    std::string snapshot()
    {
        auto project = run ("project.get");
        for (auto& t : project.at ("tracks"))
            for (auto& c : t.at ("clips"))
                for (const auto* stretched : {"warp", "pitch"})
                    if (c.contains (stretched))
                        c[stretched].erase ("state");
        return project.at ("tempoBpm").dump() + project.at ("tracks").dump();
    }

    vibe::model::Project& project() { return *dispatcher.context().project(); }
    int undoSteps() { return project().undoManager().getUndoDescriptions().size(); }
    vibe::model::StretchedAudioCache& cache() { return *vibe::stretchedAudioCache (testEngine.engine()); }

    void waitForStretching()
    {
        for (int i = 0; i < 12000 && project().warpedAudio()->isStretching(); ++i)
            pumpMessageLoop (10);
        REQUIRE_FALSE (project().warpedAudio()->isStretching());
    }

    /** Offline render (48 kHz float) of the first `seconds`. */
    juce::AudioBuffer<float> render (double seconds)
    {
        waitForStretching(); // longer than a render waits
        vibe::RenderOptions options;
        options.sampleRate = rate;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            project(), {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds)}, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                         static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        return buffer;
    }
};

/** Distance in ms between the hit near `seconds` and that time. */
double errorMs (const juce::AudioBuffer<float>& buffer, double seconds)
{
    return std::abs (hitTime (buffer, seconds) - seconds) * 1000.0;
}

double decibels (double ratio)
{
    return 20.0 * std::log10 (std::max (ratio, 1.0e-9));
}

/** What a join does to steady tones. */
struct ToneQuality
{
    double dip = 0.0;          ///< dB: the lowest level of a tone near the places, against its median
    double click = -200.0;     ///< dB: the most energy above the tones near a place, against all energy there
    double clickBetween = 0.0; ///< the median of that between the places
};

/** Checks 50 ms on both sides of `places` (seconds). A single tone is measured from moment to moment, those of a chord
   in windows of 50 ms, which tell its notes apart. */
ToneQuality toneQuality (const juce::AudioBuffer<float>& buffer, const std::vector<double>& tones,
                         const std::vector<double>& places)
{
    const auto* const data = buffer.getReadPointer (0);
    const auto half = static_cast<int> (0.05 * rate);
    const auto levelAt = [&] (double tone, int sample)
    {
        if (tones.size() == 1) // sin and cos: a quarter of a period later
        {
            const auto quarter = rate / tone / 4.0;
            const auto whole = static_cast<int> (quarter);
            const auto later =
                data[sample + whole] + (quarter - whole) * (data[sample + whole + 1] - data[sample + whole]);
            return std::hypot (static_cast<double> (data[sample]), later);
        }
        constexpr int window = 2400;
        double re = 0.0, im = 0.0;
        for (int i = 0; i < window; ++i)
        {
            const auto value = (1.0 - std::cos (twoPi * i / window)) * data[sample - window / 2 + i];
            re += value * std::cos (twoPi * tone * i / rate);
            im += value * std::sin (twoPi * tone * i / rate);
        }
        return std::hypot (re, im) * 2.0 / window;
    };
    const juce::dsp::FFT fft (10);
    juce::dsp::WindowingFunction<float> window (1024, juce::dsp::WindowingFunction<float>::blackmanHarris, false);
    const auto clickAt = [&] (int sample)
    {
        std::vector<float> bins (2048);
        std::copy_n (data + sample - 512, 1024, bins.begin());
        window.multiplyWithWindowingTable (bins.data(), 1024);
        fft.performFrequencyOnlyForwardTransform (bins.data());
        double all = 0.0, above = 0.0;
        for (int i = 0; i <= 512; ++i)
        {
            const auto energy = std::pow (static_cast<double> (bins[static_cast<std::size_t> (i)]), 2.0);
            all += energy;
            if (i * rate / 1024.0 > *std::max_element (tones.begin(), tones.end()) + 300.0)
                above += energy;
        }
        return decibels (std::sqrt (above / all));
    };
    const auto median = [] (std::vector<double> values)
    {
        std::sort (values.begin(), values.end());
        return values[values.size() / 2];
    };

    ToneQuality result;
    const auto step = tones.size() == 1 ? 12 : 240;
    for (const auto tone : tones)
    {
        std::vector<double> levels;
        double lowest = 1.0e9;
        for (const auto place : places)
            for (int i = -half; i <= half; i += step)
            {
                levels.push_back (levelAt (tone, static_cast<int> (place * rate) + i));
                lowest = std::min (lowest, levels.back());
            }
        result.dip = std::max (result.dip, decibels (median (levels) / lowest));
    }
    std::vector<double> between;
    for (const auto place : places)
    {
        for (int i = -half; i <= half; i += 240)
            result.click = std::max (result.click, clickAt (static_cast<int> (place * rate) + i));
        between.push_back (clickAt (static_cast<int> ((place + 0.25) * rate)));
    }
    result.clickBetween = median (between);
    return result;
}

juce::AudioBuffer<float> steadyTones (double seconds, const std::vector<double>& tones)
{
    juce::AudioBuffer<float> buffer (1, static_cast<int> (seconds * rate));
    for (int i = 0; i < buffer.getNumSamples(); ++i)
    {
        double value = 0.0;
        for (const auto tone : tones)
            value += 0.5 / static_cast<double> (tones.size()) * std::sin (twoPi * tone * i / rate);
        buffer.setSample (0, i, static_cast<float> (value));
    }
    return buffer;
}

/** A short click, over after 10 ms. */
void addClick (juce::AudioBuffer<float>& buffer, double seconds)
{
    const auto start = static_cast<int> (std::llround (seconds * rate));
    for (int i = 0; i < 480; ++i)
        buffer.addSample (0, start + i,
                          static_cast<float> (0.5 * std::sin (twoPi * 3000.0 * i / rate) * std::exp (-i / 96.0)));
}

struct HeardClick
{
    double time = 0.0;  ///< of its loudest sample
    double level = 0.0; ///< dB: the energy within 12 ms of it
    double rest = 0.0;  ///< the same for the loudest place 25 ms and more away: a second click, if there is one
};

HeardClick clickBetween (const juce::AudioBuffer<float>& buffer, double from, double to)
{
    const auto* data = buffer.getReadPointer (0);
    const auto first = static_cast<int> (from * rate), last = static_cast<int> (to * rate);
    const auto loudest = static_cast<int> (
        std::max_element (data + first, data + last, [] (float a, float b) { return std::abs (a) < std::abs (b); }) -
        data);
    const auto energyAround = [&] (int middle)
    {
        double sum = 1.0e-12;
        for (int i = std::max (0, middle - 576); i < std::min (buffer.getNumSamples(), middle + 576); ++i)
            sum += static_cast<double> (data[i]) * data[i];
        return std::sqrt (sum);
    };
    double rest = 1.0e-6;
    for (int i = first; i < last; i += 48)
        if (std::abs (i - loudest) >= 1200)
            rest = std::max (rest, energyAround (i));
    return {loudest / rate, decibels (energyAround (loudest)), decibels (rest)};
}

/** From the clip's hits to a marker for each: numbers them by the distance to the one before, in eighths. */
json markersForEighths (const json& transients, double bpm)
{
    json markers = json::array();
    double last = 0.0, step = 30.0 / bpm;
    int eighth = 0;
    for (const auto& hit : transients)
    {
        const auto time = hit.at ("time").get<double>();
        if (!markers.empty())
        {
            const auto steps = std::max (1, static_cast<int> (std::lround ((time - last) / step)));
            eighth += steps;
            step += 0.2 * ((time - last) / steps - step); // follows the drift
        }
        markers.push_back (marker (time, eighth * 0.5));
        last = time;
    }
    return markers;
}
} // namespace

TEST_CASE ("T-134 AC1 a hit 80 ms late lands on the grid, hits outside the neighbouring markers do not move",
           "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.08));
    const auto before = f.render (8.0);
    REQUIRE (hitTime (before, 2.58) == Approx (2.58).margin (0.0005));

    // The hits before and after it stay where they are.
    const auto clip = f.setMarkers (id, list ({marker (3.0), marker (2.58, 5.0), marker (2.0)}));
    CHECK (clip.at ("warp").at ("sourceBpm") == 120.0);
    CHECK (clip.at ("warp").at ("markerCount") == 3);
    CHECK (clip.at ("start") == 0.0);
    CHECK (clip.at ("length") == 16.0);
    CHECK (f.markersOf (id) == list ({marker (2.0, 4.0), marker (2.58, 5.0), marker (3.0, 6.0)}));

    SECTION ("at the tempo of the recording")
    {
        const auto after = f.render (8.0);
        CHECK (errorMs (after, 2.5) < 5.0);
        for (double time = 0.25; time < 8.0; time += 0.25)
            if (time <= 2.0 || time >= 3.0)
            {
                CAPTURE (time);
                CHECK (std::abs (hitTime (after, time) - hitTime (before, time)) * 1000.0 < 1.0);
            }
        // Audio that is not stretched is the file, sample by sample, up to the crossfade of 5 ms before the marker.
        CHECK (largestDifference (before, after, 0.0, 1.994) < 1.0e-6f);
        CHECK (largestDifference (before, after, 3.0, 8.0) < 1.0e-6f);
        CHECK (largestDifference (before, after, 2.96, 3.0) < 1.0e-6f); // nothing of the hit is heard before it
    }
    SECTION ("at another tempo, or with another pitch")
    {
        const auto [tempo, semitones] = GENERATE (std::pair{90.0, 0}, std::pair{150.0, 0}, std::pair{120.0, 5});
        CAPTURE (tempo, semitones);
        f.run ("transport.setTempo", {{"tempoBpm", tempo}});
        if (semitones != 0)
            f.run ("clip.setPitch", {{"clipId", id}, {"semitones", semitones}});
        const auto after = f.render (16.0 * 60.0 / tempo);
        double worst = 0.0;
        for (int beat = 1; beat < 16; ++beat)
            worst = std::max (worst, errorMs (after, beat * 60.0 / tempo));
        CAPTURE (worst);
        CHECK (worst < 5.0);
    }
    SECTION ("moved again, and back by removing the markers")
    {
        f.setMarkers (id, list ({marker (2.58, 5.25)}));
        CHECK (f.markersOf (id).size() == 3);
        CHECK (errorMs (f.render (8.0), 2.625) < 5.0);
        f.undoable ("clip.removeWarpMarkers", {{"clipId", id}, {"sourceTimes", {2.58}}});
        CHECK (f.markersOf (id) == list ({marker (2.0, 4.0), marker (3.0, 6.0)}));
        CHECK (largestDifference (before, f.render (8.0), 0.0, 8.0) < 1.0e-6f);
    }
}

TEST_CASE ("T-134 AC2 the hits of drum loops are found within 5 ms", "[warp-markers][transients]")
{
    const auto bpm = GENERATE (75.0, 92.0, 120.0, 140.0, 174.0);
    const auto [fileRate, channels] = GENERATE (std::pair{48000.0, 1}, std::pair{44100.0, 2});
    const auto pattern = GENERATE (0, 1, 2);
    CAPTURE (bpm, fileRate, pattern);
    Fixture f;
    const auto beat = 60.0 / bpm;
    Drummer drummer (16 * beat, fileRate, channels);
    for (int i = 0; i < 16; ++i)
    {
        const auto gain = 1.0 + 0.3 * drummer.random();
        if (pattern == 0) // each hit alone
        {
            drummer.play (i * beat, i % 2 == 0 ? Drum::kick : Drum::snare, gain);
            drummer.play ((i + 0.5) * beat, Drum::hat, gain);
        }
        else if (pattern == 1) // syncopated, sixteenths on the hi-hat over ringing drums
        {
            for (const auto quarter : {1, 2, 3})
                if (!(i % 4 == 2 && quarter == 2))
                    drummer.play ((i + quarter / 4.0) * beat, Drum::hat, gain);
            drummer.play (i * beat, i % 2 == 0 ? Drum::kick : Drum::snare, gain);
            if (i % 4 == 2)
                drummer.play ((i + 0.5) * beat, Drum::kick, gain);
        }
        else // triplets
            for (int third = 0; third < 3; ++third)
                drummer.play ((i + third / 3.0) * beat, third == 0 ? Drum::kick : Drum::hat, gain);
    }
    std::sort (drummer.hits.begin(), drummer.hits.end());
    const auto file = f.testEngine.tempDir().file ("loop.wav");
    REQUIRE (vibe::test::writeWav (file, drummer.buffer, fileRate, 24));
    const auto found =
        f.run ("analysis.detectTransients", {{"filePath", file.getFullPathName().toStdString()}}).at ("transients");

    REQUIRE (found.size() == drummer.hits.size()); // none missing, none invented
    double worst = 0.0;
    for (std::size_t i = 0; i < drummer.hits.size(); ++i)
        worst = std::max (worst, std::abs (found[i].at ("time").get<double>() - drummer.hits[i]) * 1000.0);
    CAPTURE (worst);
    CHECK (worst < 5.0);
}

TEST_CASE ("T-134 AC2 noise, pads and silence have hardly any hits", "[warp-markers][transients]")
{
    Fixture f;
    juce::Random random (5);
    const auto kind = GENERATE (0, 1, 2);
    CAPTURE (kind);
    juce::AudioBuffer<float> buffer (1, static_cast<int> (10 * rate));
    for (int i = 0; i < buffer.getNumSamples(); ++i)
    {
        const auto t = i / rate;
        const auto fade = std::min (1.0, t / 2.0);
        buffer.setSample (0, i,
                          static_cast<float> (kind == 0 ? 0.3 * (random.nextDouble() * 2.0 - 1.0)
                                              : kind == 1
                                                  ? fade * 0.2 *
                                                        (std::sin (twoPi * 220 * t) + std::sin (twoPi * 277.2 * t) +
                                                         std::sin (twoPi * 331 * t))
                                                  : 0.0));
    }
    const auto id = f.audioClip (0, buffer);
    const auto found = f.run ("analysis.detectTransients", {{"clipId", id}}).at ("transients");
    CAPTURE (found.dump());
    CHECK (found.size() <= (kind == 0 ? 1u : 0u)); // the noise starts suddenly
}

TEST_CASE ("T-134 AC2 the notes of a bass line are found, and nothing between them", "[warp-markers][transients]")
{
    Fixture f;
    Drummer player (10.0);
    for (int note = 0; note < 30; ++note)
    {
        const auto start = 0.2 + note * 0.32, frequency = note % 3 == 0 ? 65.0 : 55.0;
        player.hits.push_back (start);
        const auto first = static_cast<int> (std::llround (start * rate));
        for (int i = 0; i < static_cast<int> (0.32 * rate) && first + i < player.buffer.getNumSamples(); ++i)
        {
            const auto t = i / rate;
            double value = 0.0;
            for (int harmonic = 1; harmonic <= 4; ++harmonic)
                value += std::sin (twoPi * frequency * harmonic * t) / harmonic;
            player.buffer.addSample (0, first + i,
                                     static_cast<float> (0.4 * value * std::min ({1.0, t / 0.003, (0.32 - t) / 0.02}) *
                                                         std::exp (-t / 0.3)));
        }
    }
    const auto id = f.audioClip (0, player.buffer);
    const auto found = f.run ("analysis.detectTransients", {{"clipId", id}}).at ("transients");
    REQUIRE (found.size() == player.hits.size());
    for (std::size_t i = 0; i < player.hits.size(); ++i)
        CHECK (found[i].at ("time").get<double>() == Approx (player.hits[i]).margin (0.005));
}

TEST_CASE ("T-134 the range, the strength and the beats of the hits", "[warp-markers][transients]")
{
    Fixture f (90);
    const auto id = f.audioClip (4, loopWithLateHit (16, 0.0));
    const auto hits = [&] (json params) { return f.run ("analysis.detectTransients", params).at ("transients"); };
    const auto all = hits ({{"clipId", id}});
    REQUIRE (all.size() == 32);
    for (const auto& hit : all) // not warped: 1 s is 1.5 beats
        CHECK (hit.at ("beat").get<double>() == Approx (hit.at ("time").get<double>() * 1.5).margin (0.001));

    const auto some = hits ({{"clipId", id}, {"start", 0.9}, {"end", 2.0}}); // 1, 1.25, 1.5, 1.75
    REQUIRE (some.size() == 4);
    CHECK (some[0] == all[4]);
    const auto strong = hits ({{"clipId", id}, {"minStrength", 0.5}});
    CHECK (strong.size() < all.size());
    for (const auto& hit : strong)
        CHECK (hit.at ("strength") >= 0.5);

    // By default the part of the file that the clip plays, also in a loop and with warp.
    f.run ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 120}});
    f.run ("clip.setOffset", {{"clipId", id}, {"offset", 4}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 2}});
    const auto trimmed = hits ({{"clipId", id}});
    REQUIRE (trimmed.size() == 4);
    CHECK (trimmed[0].at ("time").get<double>() == Approx (2.0).margin (0.005));
    CHECK (trimmed[0].at ("beat").get<double>() == Approx (4.0).margin (0.01));
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 4}, {"loopLength", 1}});
    CHECK (hits ({{"clipId", id}}).size() == 2);
    CHECK (hits ({{"clipId", id}, {"start", 0}, {"end", 100}}).size() == 32);

    const auto path = f.testEngine.tempDir().file ("source.wav").getFullPathName().toStdString();
    const auto ofFile = hits ({{"filePath", path}});
    CHECK (ofFile.size() == 32);
    CHECK_FALSE (ofFile[0].contains ("beat"));
    f.fails ("analysis.detectTransients", json::object(), "params.filePath");
    f.fails ("analysis.detectTransients", {{"filePath", path}, {"clipId", id}}, "params.clipId");
    f.fails ("analysis.detectTransients", {{"filePath", path}, {"start", 2}, {"end", 1}}, "params.end");
    f.fails ("analysis.detectTransients", {{"clipId", "nope"}}, "", ErrorCode::clipNotFound);
}

TEST_CASE ("T-134 AC3 markers cannot cross", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.08));
    const auto set = [&] (const json& markers) { return json{{"clipId", id}, {"markers", markers}}; };
    const auto beatOf = [] (int index) { return "params.markers[" + std::to_string (index) + "].beat"; };

    // Among those of the call, whatever their order.
    f.fails ("clip.setWarpMarkers", set (list ({marker (1.0, 4.0), marker (2.0, 3.0)})), beatOf (1));
    f.fails ("clip.setWarpMarkers", set (list ({marker (2.0, 3.0), marker (1.0, 4.0)})), beatOf (0));
    f.fails ("clip.setWarpMarkers", set (list ({marker (1.0, 2.0), marker (2.0, 2.0)})), beatOf (1));

    // With those the clip has.
    f.setMarkers (id, list ({marker (1.0, 2.0), marker (2.58, 5.0), marker (3.0, 6.0)}));
    f.fails ("clip.setWarpMarkers", set (list ({marker (2.58, 6.5)})), beatOf (0));
    f.fails ("clip.setWarpMarkers", set (list ({marker (2.58, 1.5)})), beatOf (0));
    f.fails ("clip.setWarpMarkers", set (list ({marker (2.0, 5.5)})), beatOf (0));
    f.run ("clip.setWarpMarkers", set (list ({marker (2.58, 6.5), marker (3.0, 7.0)}))); // together they can move

    // The same time twice, stretched too much, outside the file.
    f.fails ("clip.setWarpMarkers", set (list ({marker (4.0, 9.0), marker (4.0001, 9.1)})),
             "params.markers[1].sourceTime");
    f.fails ("clip.setWarpMarkers", set (list ({marker (1.0, 2.0), marker (1.0001, 2.1)})),
             "params.markers[1].sourceTime");
    f.fails ("clip.setWarpMarkers", set (list ({marker (4.0, 1000.0)})), beatOf (0));
    f.fails ("clip.setWarpMarkers", set (list ({marker (8.1, 20.0)})), "params.markers[0].sourceTime");
    f.fails ("clip.setWarpMarkers", set (list ({marker (1.0, -1.0)})), "");
    f.fails ("clip.setWarpMarkers", set (json::array()), "");
    f.fails ("clip.setWarpMarkers", {{"clipId", "nope"}, {"markers", list ({marker (1.0)})}}, "",
             ErrorCode::clipNotFound);
    f.fails ("clip.removeWarpMarkers", {{"clipId", id}, {"sourceTimes", {1.0, 1.5}}}, "params.sourceTimes[1]");

    // Beyond the maximum project length (48 hours = 345600 beats), also if the clip itself stays short.
    f.run ("clip.removeWarpMarkers", {{"clipId", id}});
    f.run ("clip.resize", {{"clipId", id}, {"length", 4}});
    for (const auto beat : {345601.0, 1.0e9, 1.0e16, 1.0e300})
        f.fails ("clip.setWarpMarkers", set (list ({marker (0.0, 1.0), marker (1.0, beat)})), beatOf (1));
    f.fails ("clip.setWarpMarkers", set (list ({marker (1.0, 1.0e16)})), beatOf (0));
    f.fails ("clip.setWarpMarkers", set (list ({marker (1.0, 345599.0)})), "params.markers"); // the rest of the file
    CHECK (f.cache().readyCount() == 0);
    f.run ("clip.setWarpMarkers", set (list ({marker (1.0, 2.0), marker (3.0, 7.0)})));

    // No change, no undo step.
    const auto steps = f.undoSteps();
    f.run ("clip.setWarpMarkers", set (list ({marker (1.0, 2.0), marker (3.0002)})));
    CHECK (f.undoSteps() == steps);
    json many = json::array();
    for (int i = 0; i <= 10000; ++i)
        many.push_back (marker (0.0007 * i));
    f.fails ("clip.setWarpMarkers", set (many), "", ErrorCode::limitExceeded);
}

TEST_CASE ("T-134 AC3 markers undo in one step and survive save and open", "[warp-markers][project-file]")
{
    Fixture f (100);
    const auto id = f.audioClip (2, loopWithLateHit (16, 0.08));
    f.setMarkers (id, list ({marker (0.1 / 3.0, 0.1), marker (2.58, 5.0), marker (3.0, 6.0)})); // checks undo and redo
    f.undoable ("clip.removeWarpMarkers", {{"clipId", id}, {"sourceTimes", {3.0}}});
    f.undoable ("clip.removeWarpMarkers", {{"clipId", id}});
    CHECK (f.markersOf (id).empty());
    CHECK_FALSE (f.clip (id).at ("warp").contains ("markerCount"));
    f.run ("edit.undo");
    f.run ("edit.undo");

    const auto before = f.snapshot();
    const auto markers = f.markersOf (id);
    REQUIRE (markers.size() == 3);
    const auto rendered = f.render (12.0);
    const auto stretches = f.cache().completedCount();
    const auto folder = f.testEngine.tempDir().file ("markers.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.new");
    f.run ("project.open", {{"path", folder}});
    CHECK (f.snapshot() == before);
    CHECK (f.markersOf (id) == markers);
    CHECK_FALSE (f.run ("project.get").at ("dirty").get<bool>());
    CHECK (juce::exactlyEqual (largestDifference (f.render (12.0), rendered, 0.0, 12.0), 0.0f));
    CHECK (f.cache().completedCount() == stretches); // exactly the same markers: nothing to stretch again
}

TEST_CASE ("T-134 AC4 a drifting recording of 4:43 is put on the grid with one query and one call", "[warp-markers]")
{
    Fixture f;
    const auto recording = driftingRecording (283.0, 97.0);
    const auto id = f.audioClip (4, recording.buffer); // room for the first hit
    const auto found = f.run ("analysis.detectTransients", {{"clipId", id}}).at ("transients");
    REQUIRE (found.size() == recording.hits.size());

    const auto markers = markersForEighths (found, 97.0);
    REQUIRE (markers.back().at ("beat") == 0.5 * static_cast<double> (recording.hits.size() - 1));
    const auto clip = f.setMarkers (id, markers); // checks that it is one undo step
    CHECK (clip.at ("warp").at ("markerCount") == markers.size());
    CHECK (clip.at ("start") == 4.0);
    CHECK (clip.at ("length").get<double>() > markers.back().at ("beat").get<double>()); // to the end of the file

    const auto rendered = f.render (2.0 + 0.25 * static_cast<double> (recording.hits.size()));
    double worst = 0.0;
    for (std::size_t i = 0; i < recording.hits.size(); ++i)
        worst = std::max (worst, errorMs (rendered, 2.0 + 0.25 * static_cast<double> (i)));
    CAPTURE (recording.hits.size(), worst);
    CHECK (worst < 10.0);
}

TEST_CASE ("T-134 steady tones and chords go on through 37 markers", "[warp-markers][warp-tones]")
{
    const auto tones = GENERATE (std::vector<double>{55.0}, std::vector<double>{110.0}, std::vector<double>{220.0},
                                 std::vector<double>{440.0}, std::vector<double>{1000.0},
                                 std::vector<double>{196.0, 246.94, 293.66, 440.0});
    const auto [jitter, tempo] = GENERATE (std::pair{0.005, 120.0}, std::pair{0.02, 120.0}, std::pair{0.02, 90.0});
    CAPTURE (tones, jitter, tempo);
    Fixture f;
    const auto id = f.audioClip (0, steadyTones (19.5, tones)); // no noise at all, which is harder for the stretcher
    juce::Random random (static_cast<int> (tones.front()));
    json markers = json::array();
    std::vector<double> places;
    for (int i = 1; i <= 37; ++i)
    {
        markers.push_back (marker (i * 0.5 + jitter * (random.nextDouble() * 2.0 - 1.0), i));
        places.push_back (i * 60.0 / tempo);
    }
    f.run ("clip.setWarpMarkers", {{"clipId", id}, {"markers", markers}});
    f.run ("transport.setTempo", {{"tempoBpm", tempo}});
    const auto quality = toneQuality (f.render (38.2 * 60.0 / tempo), tones, places);
    CAPTURE (quality.dip, quality.click, quality.clickBetween);
    CHECK (quality.dip < (tones.size() == 1 ? 0.3 : 1.0));
    CHECK (quality.click < -55.0);
}

TEST_CASE ("T-134 steady tones go on where a stretched part meets the untouched file", "[warp-markers][warp-tones]")
{
    const auto tones = GENERATE (std::vector<double>{55.0}, std::vector<double>{110.0}, std::vector<double>{220.0},
                                 std::vector<double>{440.0}, std::vector<double>{1000.0},
                                 std::vector<double>{196.0, 246.94, 293.66, 440.0});
    const auto shift = GENERATE (0.0137, -0.0311, 0.2071); // seconds: any phase
    CAPTURE (tones, shift);
    Fixture f;
    const auto source = steadyTones (8.0, tones);
    const auto id = f.audioClip (0, source);
    // As it is up to 2 s, then stretched, and from 4 s on only moved.
    f.run ("clip.setWarpMarkers",
           {{"clipId", id}, {"markers", list ({marker (2.0), marker (4.0, 8.0 + 2.0 * shift)})}});
    const auto rendered = f.render (7.5);
    const auto quality = toneQuality (rendered, tones, {2.0, 3.75 + shift, 3.85 + shift, 3.95 + shift, 4.0 + shift});
    CAPTURE (quality.dip, quality.click, quality.clickBetween);
    CHECK (quality.dip < 1.0);
    CHECK (quality.click < -50.0);

    // The file itself from shortly before the marker on, so that a hit there keeps its attack.
    const auto moved = static_cast<int> (std::llround (shift * rate));
    float largest = 0.0f;
    for (int i = static_cast<int> (3.96 * rate); i < static_cast<int> (7.0 * rate); ++i)
        largest = std::max (largest, std::abs (rendered.getSample (0, i + moved) - source.getSample (0, i)));
    CHECK (largest < 1.0e-6f);
}

TEST_CASE ("T-134 hits near markers where the untouched file begins or ends are heard once",
           "[warp-markers][warp-joins]")
{
    const auto ratio = GENERATE (0.5, 0.75, 1.33, 2.0);
    const std::vector<double> distances{0.02, 0.04, 0.055, 0.07, 0.09};
    Fixture f;
    // For each distance 1 s that is stretched, between 1.5 s that only move. Clicks at the distance from both markers.
    const auto begin = [] (std::size_t i) { return 1.5 + 2.5 * static_cast<double> (i); };
    juce::AudioBuffer<float> source (1, static_cast<int> (begin (distances.size()) * rate));
    source.clear();
    for (std::size_t i = 0; i < distances.size(); ++i)
        for (const auto time : {-distances[i], distances[i], 1.0 - distances[i], 1.0 + distances[i]})
            addClick (source, begin (i) + time);
    const auto id = f.audioClip (0, source);
    const auto original = clickBetween (source, begin (0) - 0.2, begin (0));
    const auto peakDelay = original.time - (begin (0) - distances[0]);

    // `outside`: the ratio of the other parts. If it is not exactly 1, all is stretched and there are no joins.
    const auto beginTarget = [&] (std::size_t i, double outside)
    { return 1.5 + (1.5 * outside + ratio) * static_cast<double> (i); };
    const auto renderWith = [&] (double outside)
    {
        json markers = json::array();
        for (std::size_t i = 0; i < distances.size(); ++i)
        {
            markers.push_back (marker (begin (i), beginTarget (i, outside) * 2.0));
            markers.push_back (marker (begin (i) + 1.0, (beginTarget (i, outside) + ratio) * 2.0));
        }
        f.run ("clip.setWarpMarkers", {{"clipId", id}, {"markers", markers}});
        return f.render (beginTarget (distances.size(), outside) - 0.5);
    };
    const auto rendered = renderWith (1.0), stretchedOnly = renderWith (1.002);

    for (std::size_t i = 0; i < distances.size(); ++i)
    {
        const auto distance = distances[i], start = beginTarget (i, 1.0), end = start + ratio;
        const auto check = [&] (const char* where, const HeardClick& heard, double expected, double level,
                                double levelTolerance, double timeTolerance)
        {
            const auto late = (heard.time - peakDelay - expected) * 1000.0;
            const auto louder = heard.level - level, second = heard.rest - heard.level;
            CAPTURE (ratio, where, distance, late, louder, second);
            CHECK (std::abs (late) < timeTolerance);
            CHECK (std::abs (louder) < levelTolerance);
            CHECK (second < -8.0);
        };
        const auto pad = 0.005; // the markers' own surroundings
        check ("before the first marker", clickBetween (rendered, start - 0.3, start), start - distance, original.level,
               0.1, 0.1);
        check ("after the last marker", clickBetween (rendered, end + pad, end + 0.3), end + distance, original.level,
               0.1, 0.1);
        // Stretching itself makes short clicks up to 10 dB quieter. The joins must not add to that.
        const auto alone = beginTarget (i, 1.002);
        check ("after the first marker", clickBetween (rendered, start + pad, start + 0.3), start + distance * ratio,
               clickBetween (stretchedOnly, alone + pad, alone + 0.3).level, 6.0, 8.0);
        check ("before the last marker", clickBetween (rendered, end - 0.3, end), end - distance * ratio,
               clickBetween (stretchedOnly, alone + ratio - 0.3, alone + ratio).level, 6.0, 9.0);
    }
}

TEST_CASE ("T-134 steady tones go on from markers close together into the untouched file", "[warp-markers][warp-tones]")
{
    const auto gap = GENERATE (0.1, 0.03, 0.01, 0.002);
    const auto tone = GENERATE (110.0, 440.0);
    CAPTURE (gap, tone);
    Fixture f;
    const auto id = f.audioClip (0, steadyTones (6.0, {tone}));
    juce::Random random (3);
    json markers = json::array ({marker (2.0)});
    for (int i = 1; i * gap < 0.999; ++i)
        markers.push_back (marker (2.0 + i * gap, (2.0 + (i + 0.2 * random.nextDouble()) * gap) * 2.0));
    markers.push_back (marker (3.0, 3.0137 * 2.0));
    f.run ("clip.setWarpMarkers", {{"clipId", id}, {"markers", markers}});
    const auto quality = toneQuality (f.render (4.0), {tone}, {2.75, 2.85, 2.95, 3.0137, 3.1});
    CAPTURE (quality.dip, quality.click, quality.clickBetween);
    CHECK (quality.dip < 2.0);
    CHECK (quality.click < -50.0);
}

TEST_CASE ("T-134 steady tones go on into the untouched file after strong stretches", "[warp-markers][warp-tones]")
{
    // Not 1000 Hz: at twice the length the stretcher alone lets it dip by 2 dB, without any join.
    const auto tones = GENERATE (std::vector<double>{55.0}, std::vector<double>{110.0}, std::vector<double>{220.0},
                                 std::vector<double>{440.0}, std::vector<double>{196.0, 246.94, 293.66, 440.0});
    const auto ratio = GENERATE (0.5, 0.75, 1.33, 2.0);
    const auto length = GENERATE (1.0, 1.0037); // seconds: another phase
    CAPTURE (tones, ratio, length);
    Fixture f;
    const auto id = f.audioClip (0, steadyTones (6.0, tones));
    const auto end = 2.0 + length * ratio;
    f.run ("clip.setWarpMarkers",
           {{"clipId", id}, {"markers", list ({marker (2.0), marker (2.0 + length, end * 2.0)})}});
    const auto quality = toneQuality (f.render (end + 1.0), tones, {end - 0.2, end - 0.1, end, end + 0.1});
    CAPTURE (quality.dip, quality.click, quality.clickBetween);
    CHECK (quality.dip < 1.5);
    CHECK (quality.click < -50.0);
}

TEST_CASE ("T-134 what follows from the markers is calculated once", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.08));
    f.run ("clip.setWarpMarkers", {{"clipId", id}, {"markers", list ({marker (2.0), marker (2.58, 5.0)})}});
    const auto& contents = f.cache().warpContents();
    const auto count = contents.calculatedCount();
    CHECK (count == 1);
    f.run ("clip.setGain", {{"clipId", id}, {"gainDb", -3}});
    f.run ("clip.split", {{"clipId", id}, {"beat", 8}});
    f.run ("project.get");
    CHECK (contents.calculatedCount() == count);
    // Not used for other markers, another tempo or another source tempo.
    f.run ("clip.setWarpMarkers", {{"clipId", id}, {"markers", list ({marker (2.58, 5.1)})}});
    CHECK (contents.calculatedCount() == count + 1);
    f.run ("transport.setTempo", {{"tempoBpm", 100}}); // two clips with different markers
    CHECK (contents.calculatedCount() == count + 3);
    f.run ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 119}});
    CHECK (contents.calculatedCount() == count + 4);
}

TEST_CASE ("T-134 the length and place of a clip with markers", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (4, loopWithLateHit (16, 0.0)); // 8 s
    const auto length = [&] { return f.clip (id).at ("length").get<double>(); };

    // It played to the end of the file, so it still does.
    f.setMarkers (id, list ({marker (1.0), marker (3.0, 7.0)}));
    CHECK (length() == Approx (17.0));
    f.setMarkers (id, list ({marker (3.0, 5.0)}));
    CHECK (length() == Approx (15.0));
    // Not if it was shorter.
    f.run ("clip.resize", {{"clipId", id}, {"length", 10}});
    f.setMarkers (id, list ({marker (3.0, 7.0)}));
    CHECK (length() == Approx (10.0));
    // Unless there is not that much audio any more.
    f.setMarkers (id, list ({marker (3.0, 2.5), marker (7.9, 6.0)}));
    CHECK (length() == Approx (6.2));
    f.undoable ("clip.removeWarpMarkers", {{"clipId", id}});
    CHECK (length() == Approx (16.0));

    // No room to get longer.
    f.audioClip (20, loopWithLateHit (4, 0.0), "next.wav");
    f.fails ("clip.setWarpMarkers", {{"clipId", id}, {"markers", list ({marker (3.0, 7.0)})}}, "",
             ErrorCode::clipOverlap);

    // The file begins later, or before beat 0: what is there is not heard, the rest is where the marker says.
    f.setMarkers (id, list ({marker (1.0, 1.0)}));
    CHECK (length() == Approx (15.0));
    auto rendered = f.render (9.0);
    CHECK (errorMs (rendered, 2.5) < 5.0); // the kick on 1 s of the file, on beat 1 of the clip
    CHECK (errorMs (rendered, 3.0) < 5.0);
    f.fails ("clip.setWarpMarkers", {{"clipId", id}, {"markers", list ({marker (0.2)})}}, "params.markers[0].beat");
    f.run ("clip.resize", {{"clipId", id}, {"length", 12}});
    f.setMarkers (id, list ({marker (1.0, 4.0)}));
    CHECK (length() == Approx (12.0));
    rendered = f.render (9.0);
    CHECK (rendered.getMagnitude (0, static_cast<int> (2.99 * rate)) < 1.0e-6f); // silence before the file
    CHECK (errorMs (rendered, 4.0) < 5.0);
}

TEST_CASE ("T-134 clip.setWarp on a clip with markers", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.0));
    f.setMarkers (id, list ({marker (1.0), marker (3.0, 7.0)}));
    const auto markers = f.markersOf (id);

    SECTION ("another source tempo changes only what is outside the markers")
    {
        const auto clip =
            f.undoable ("clip.setWarp", {{"clipId", id}, {"enabled", true}, {"sourceBpm", 60}}).at ("clip");
        CHECK (f.markersOf (id) == markers);
        CHECK (clip.at ("length").get<double>() == Approx (7.0 + 5.0)); // 5 s at 60 BPM
    }
    SECTION ("switched off, it plays the same part of its file")
    {
        f.run ("clip.setOffset", {{"clipId", id}, {"offset", 4.5}}); // 2 s in the file
        f.run ("clip.resize", {{"clipId", id}, {"length", 4.5}});    // to 4 s
        const auto clip = f.undoable ("clip.setWarp", {{"clipId", id}, {"enabled", false}}).at ("clip");
        CHECK_FALSE (clip.contains ("warp"));
        CHECK (clip.at ("offset").get<double>() == Approx (4.0));
        CHECK (clip.at ("length").get<double>() == Approx (4.0));
        CHECK (f.markersOf (id).empty());
        CHECK (errorMs (f.render (2.0), 0.5) < 1.0);
    }
    SECTION ("switched off, a loop repeats the same part of the file")
    {
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 4.5}, {"loopLength", 2.5}});
        const auto clip = f.undoable ("clip.setWarp", {{"clipId", id}, {"enabled", false}}).at ("clip");
        CHECK (clip.at ("loop").at ("start").get<double>() == Approx (4.0));
        CHECK (clip.at ("loop").at ("length").get<double>() == Approx (2.0));
        CHECK (clip.at ("length") == f.clip (id).at ("length"));
    }
}

TEST_CASE ("T-134 split, duplicate and loop keep the markers", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.08));
    f.setMarkers (id, list ({marker (2.0), marker (2.58, 5.0), marker (3.0)}));
    const auto whole = f.render (8.0);

    SECTION ("split")
    {
        const auto split = f.undoable ("clip.split", {{"clipId", id}, {"beat", 4.75}});
        CHECK (split.at ("second").at ("warp").at ("markerCount") == 3);
        CHECK (largestDifference (whole, f.render (8.0), 0.0, 8.0) < 1.0e-4f);
    }
    SECTION ("duplicate")
    {
        f.run ("clip.duplicate", {{"clipId", id}, {"start", 16}});
        CHECK (errorMs (f.render (16.0), 10.5) < 5.0);
    }
    SECTION ("loop")
    {
        f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 4}, {"loopLength", 2}});
        const auto looped = f.render (8.0);
        for (const auto time : {0.5, 1.5, 2.5, 7.5})
            CHECK (errorMs (looped, time) < 5.0);
    }
}

TEST_CASE ("T-134 peaks show the audio where the markers put it", "[warp-markers][peaks]")
{
    // Silence with one click at 2.58 s.
    Fixture f;
    juce::AudioBuffer<float> buffer (1, static_cast<int> (8 * rate));
    buffer.clear();
    for (int i = 0; i < 100; ++i)
        buffer.setSample (0, static_cast<int> (2.58 * rate) + i, 0.5f);
    const auto id = f.audioClip (0, buffer);
    const auto loudest = [&]
    {
        const auto peaks = f.run ("clip.getPeaks", {{"clipId", id}, {"pointsPerBeat", 50}});
        const auto maxima = peaks.at ("channels")[0].at ("max").get<std::vector<double>>();
        return static_cast<double> (std::max_element (maxima.begin(), maxima.end()) - maxima.begin()) / 50.0;
    };
    CHECK (loudest() == Approx (5.16).margin (0.021));
    f.setMarkers (id, list ({marker (2.0), marker (2.58, 5.0), marker (3.0)}));
    CHECK (loudest() == Approx (5.0).margin (0.021));
}

TEST_CASE ("T-134 markers that change nothing need no stretched audio", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.0));
    const auto clip = f.setMarkers (id, list ({marker (1.0), marker (2.5), marker (4.0)}));
    CHECK (clip.at ("warp").at ("state") == "ready");
    CHECK (clip.at ("length") == 16.0);
    f.render (1.0);
    CHECK (f.cache().completedCount() == 0);
}

TEST_CASE ("T-134 before the audio is ready a clip with markers plays roughly in time", "[warp-markers]")
{
    Fixture f;
    f.cache().setHooksForTests ({[] (const juce::File&, const juce::File&, const vibe::audio::StretchSettings&,
                                     const std::atomic<bool>& cancel, std::atomic<std::int64_t>&)
                                 {
                                     while (!cancel)
                                         juce::Thread::sleep (2);
                                     return vibe::audio::StretchResult{};
                                 },
                                 {}});
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.0));
    const auto clip = f.setMarkers (id, list ({marker (1.0), marker (3.0, 8.0), marker (5.0, 10.0)}));
    CHECK (clip.at ("warp").at ("state") == "stretching");
    auto* const audioClip = vibe::model::findAudioClip (f.project().edit(), id);
    REQUIRE (audioClip != nullptr);
    CHECK (vibeWarpedPlayback (*audioClip).speedRatio == Approx (3.0 / 4.0)); // in the middle: beat 8 of 16
    f.run ("clip.setLoop", {{"clipId", id}, {"enabled", true}, {"loopStart", 2}, {"loopLength", 6}});
    const auto looped = vibeWarpedPlayback (*audioClip);
    CHECK (looped.speedRatio == Approx (2.0 / 3.0));
    CHECK (looped.loopRange.getStart().inSeconds() == Approx (1.0)); // of the file
    CHECK (looped.loopRange.getLength().inSeconds() == Approx (3.0));
}

TEST_CASE ("T-134 undo and redo make the audio they need and play it", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.08));
    auto* const clip = vibe::model::findAudioClip (f.project().edit(), id);
    REQUIRE (clip != nullptr);
    const auto played = [&] { return vibeWarpedPlayback (*clip).file.getFile(); };
    const auto original = played();
    // Undone before its audio was made: the work is cancelled, and redo starts it again.
    f.run ("clip.setWarpMarkers", {{"clipId", id}, {"markers", list ({marker (2.0), marker (2.58, 5.0)})}});
    f.run ("edit.undo");
    CHECK (f.cache().readyCount() == 0);
    f.run ("edit.redo");
    f.waitForStretching();
    CHECK (f.clip (id).at ("warp").at ("state") == "ready");
    CHECK (played() != original);
    f.run ("edit.undo");
    CHECK (played() == original);
}

TEST_CASE ("T-134 version.diff reports changed markers", "[warp-markers][versions]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.08));
    f.setMarkers (id, list ({marker (2.0), marker (2.58, 5.0), marker (3.0)}));
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("diff.vibe").getFullPathName().toStdString()}});
    const auto version = f.run ("version.save", {{"name", "a"}}).at ("version").at ("id");
    f.setMarkers (id, list ({marker (2.58, 5.1)}));
    const auto changes = f.run ("version.diff", {{"from", version}, {"to", "current"}}).at ("changes");
    REQUIRE (changes.size() == 1);
    CHECK (changes[0].at ("property") == "warpMarkers");
    CHECK (changes[0].at ("from") == 3);
    CHECK (changes[0].at ("to") == 3);
}

TEST_CASE ("T-134 the strongest stretches allowed between markers do not break the audio", "[warp-markers]")
{
    Fixture f;
    const auto id = f.audioClip (0, loopWithLateHit (16, 0.0));
    // 5000 and 5 beats per minute of the file.
    f.setMarkers (id, list ({marker (1.0), marker (1.02, 3.6), marker (3.0, 3.8), marker (3.0006, 3.805)}));
    const auto rendered = f.render (8.0);
    CHECK (rendered.getMagnitude (0, rendered.getNumSamples()) < 2.0f);
    // 2 s of the file are squeezed into 0.1 s: the hits at 2.5 and 3 s, on beats 3.749 and 3.8, 25 ms apart. Both are
    // heard (hitTime() finds the first one within 30 ms of the time it is given).
    CHECK (hitTime (rendered, 1.86) == Approx (1.8747).margin (0.005));
    CHECK (hitTime (rendered, 1.925) == Approx (1.9).margin (0.005));
    // The hit at 3.5 s of the file, 0.9988 beats after the last marker.
    const auto later = (3.805 + (3.5 - 3.0006) * 2.0) * 0.5;
    CHECK (errorMs (rendered, later) < 5.0);
}

TEST_CASE ("T-134 time maps", "[warp-markers]")
{
    using vibe::audio::TimeMap;
    using Points = std::vector<vibe::audio::TimeMapPoint>;
    const TimeMap even (2.0);
    CHECK (even.targetAt (3.0) == Approx (6.0));
    CHECK (even.sourceAt (6.0) == Approx (3.0));
    CHECK (even.simplified (5.0, 1.0e-6) == Points{{0.0, 0.0}, {5.0, 10.0}});

    const TimeMap map (1.0, {{1.0, 2.0}, {2.0, 4.0}, {4.0, 5.0}});
    for (const auto [source, target] : Points{{0.0, 1.0}, {1.0, 2.0}, {1.5, 3.0}, {2.0, 4.0}, {3.0, 4.5}, {6.0, 7.0}})
    {
        CHECK (map.targetAt (source) == Approx (target));
        CHECK (map.sourceAt (target) == Approx (source));
    }
    CHECK (map.simplified (6.0, 1.0e-6).size() == 5);

    // A slow curve is not a straight line, however close its points are.
    Points curve;
    for (int i = 1; i < 5000; ++i)
        curve.push_back ({i * 0.01, i * 0.01 + 1.0e-9 * i * i});
    const auto simple = TimeMap (1.0, curve).simplified (50.0, 1.0e-6);
    CHECK (simple.size() < curve.size() / 5);
    const TimeMap again (1.0, simple);
    for (const auto& point : curve)
        if (std::abs (again.targetAt (point.source) - point.target) > 1.1e-6)
            FAIL ("moved at " << point.source);
}
