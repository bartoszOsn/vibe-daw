// T-150: analysis.masking: which tracks hide each other, in which band and bars.
// AC1: a bass and a kick that share 60-100 Hz in bars 3-4 only are reported there, tracks without overlap are not.
// AC2: turning one of them down by 12 dB (fader or group), or an EQ cut, ends the finding.
// AC3: 16 tracks of 3 minutes take less than 60 s.
// Also: sidechain, mute, solo, groups, one track against all, a normal mix, and the table for the EQ panel's copy of
// the calculation (ui/test/masking.test.ts).

#include "support/DeviceMeasurement.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/Masking.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
#include <numbers>
#include <random>
#include <set>
#include <string>
#include <vector>

using Catch::Matchers::WithinAbs;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;

namespace
{
constexpr double rate = 48000.0;
constexpr double secondsPerBeat = 0.5; // 120 BPM

/** A dense, steady sound between two frequencies. */
void addBand (std::vector<float>& audio, double lowHz, double highHz, double levelDb, double startBeat, double endBeat)
{
    std::mt19937 random (static_cast<unsigned int> (lowHz * 7.0 + startBeat));
    std::uniform_real_distribution<double> phase (0.0, 2.0 * std::numbers::pi);
    const int partials = 24;
    const auto gain = std::pow (10.0, levelDb / 20.0) / std::sqrt (partials);
    const auto first = static_cast<std::size_t> (startBeat * secondsPerBeat * rate);
    const auto end = std::min (audio.size(), static_cast<std::size_t> (endBeat * secondsPerBeat * rate));
    for (int p = 0; p < partials; ++p)
    {
        const auto step = 2.0 * std::numbers::pi / rate * lowHz * std::pow (highHz / lowHz, (p + 0.5) / partials);
        const auto offset = phase (random);
        for (auto n = first; n < end; ++n)
            audio[n] += static_cast<float> (gain * std::sin (offset + step * static_cast<double> (n)));
    }
}

/** Shapes the sound into one decaying hit per beat (or every `everyBeats`). */
void makeHits (std::vector<float>& audio, double decaySeconds, double everyBeats = 1.0, double firstBeat = 0.0)
{
    const auto period = everyBeats * secondsPerBeat * rate;
    for (std::size_t n = 0; n < audio.size(); ++n)
    {
        const auto position = static_cast<double> (n) - firstBeat * secondsPerBeat * rate;
        const auto since = position < 0.0 ? period : std::fmod (position, period);
        audio[n] *= static_cast<float> (std::exp (-since / (decaySeconds * rate)));
    }
}

struct Song
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    double beats;
    int files = 0;

    explicit Song (double lengthBeats = 32.0)
        : beats (lengthBeats)
    {
        call ("project.new");
    }

    json call (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        vibe::test::pumpMessageLoop (5);
        return result.value();
    }

    /** An audio track whose clip is filled by `fill`. */
    std::string add (const std::string& name, const std::function<void (std::vector<float>&)>& fill)
    {
        std::vector<float> audio (static_cast<std::size_t> (beats * secondsPerBeat * rate), 0.0f);
        fill (audio);
        juce::AudioBuffer<float> buffer (1, static_cast<int> (audio.size()));
        std::copy (audio.begin(), audio.end(), buffer.getWritePointer (0));
        const auto file = testEngine.tempDir().file ("track" + juce::String (++files) + ".wav");
        REQUIRE (vibe::test::writeWav (file, buffer, rate, 32));
        const std::string id = call ("track.create", {{"kind", "audio"}, {"name", name}}).at ("track").at ("id");
        call ("clip.importAudio", {{"trackId", id}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0}});
        return id;
    }

    json masking (const json& params = json::object()) { return call ("analysis.masking", params); }

    std::string refusal (const json& params)
    {
        const auto result = dispatcher.dispatch ("analysis.masking", params);
        REQUIRE (!result.ok());
        CHECK (result.error().code == ErrorCode::invalidParams);
        return result.error().message;
    }
};

/** 8 bars. The kick hits on every beat at 60-100 Hz; the bass plays there in bars 3-4 only, else higher. */
struct BassAndKick : Song
{
    std::string kick = add ("Kick",
                            [] (auto& audio)
                            {
                                addBand (audio, 60, 100, -10, 0, 32);
                                makeHits (audio, 0.12);
                            });
    std::string bass = add ("Bass",
                            [] (auto& audio)
                            {
                                addBand (audio, 150, 240, -16, 0, 8);
                                addBand (audio, 60, 100, -16, 8, 16);
                                addBand (audio, 150, 240, -16, 16, 32);
                            });
    std::string keys = add ("Keys", [] (auto& audio) { addBand (audio, 500, 1200, -20, 0, 32); });
    std::string hat = add ("Hat", [] (auto& audio) { addBand (audio, 7000, 12000, -30, 0, 32); });
};
} // namespace

TEST_CASE ("T-150 AC1 a bass and a kick that share 60-100 Hz in bars 3-4 only are reported there, others are not",
           "[analysis][commands][masking]")
{
    BassAndKick song;
    const auto result = song.masking();
    INFO (result.dump (1));
    REQUIRE (result.at ("findings").size() == 1);
    const auto& finding = result.at ("findings").front();
    const std::set<std::string> pair{finding.at ("hiddenTrackId"), finding.at ("maskingTrackId")};
    CHECK (pair == std::set<std::string>{song.bass, song.kick});
    CHECK_THAT (finding.at ("lowHz").get<double>(), WithinAbs (60.0, 8.0));
    CHECK_THAT (finding.at ("highHz").get<double>(), WithinAbs (100.0, 12.0));
    CHECK (finding.at ("ranges") == json::array ({{{"start", 8.0}, {"end", 16.0}}}));
    CHECK (finding.at ("strength").get<double>() >= 0.5);
    const auto text = finding.at ("description").get<std::string>();
    CHECK (text.find ("in bars 3-4: ") != std::string::npos);
    CHECK (text.find ("cut the other in this band") != std::string::npos);
    CHECK (result.at ("description").get<std::string>().find (text) != std::string::npos);
    CHECK (result.at ("comparedTrackIds").size() == 4);
    CHECK (result.at ("skippedTracks").empty());

    // Only a part of the song: without bars 3-4 there is nothing, and half of them is reported as such.
    CHECK (song.masking ({{"start", 16}, {"end", 32}}).at ("findings").empty());
    const auto half = song.masking ({{"start", 0}, {"end", 12}}).at ("findings");
    REQUIRE (half.size() == 1);
    CHECK (half.front().at ("ranges") == json::array ({{{"start", 8.0}, {"end", 12.0}}}));
}

TEST_CASE ("T-150 AC2 turning one of the pair down by 12 dB ends the finding, by its fader or its group",
           "[analysis][commands][masking]")
{
    BassAndKick song;
    REQUIRE (song.masking().at ("findings").size() == 1);
    for (const auto& id : {song.bass, song.kick})
    {
        song.call ("mixer.setVolume", {{"trackId", id}, {"volumeDb", -12}});
        const auto after = song.masking();
        INFO (after.dump (1));
        CHECK (after.at ("findings").empty());
        song.call ("mixer.setVolume", {{"trackId", id}, {"volumeDb", 0}});
    }

    const std::string group = song.call ("track.group", {{"trackIds", {song.bass, song.keys}}}).at ("group").at ("id");
    CHECK (song.masking().at ("findings").size() == 1);
    song.call ("mixer.setVolume", {{"trackId", group}, {"volumeDb", -12}});
    CHECK (song.masking().at ("findings").empty());
}

TEST_CASE ("T-150 AC2 an EQ cut at 200-400 Hz, on the track or on its group, ends the finding there",
           "[analysis][commands][masking]")
{
    Song song (16.0);
    song.add ("Pad", [] (auto& audio) { addBand (audio, 200, 400, -18, 0, 16); });
    // Its main sound is higher, so that it stays audible after the cut.
    const auto guitar = song.add ("Guitar",
                                  [] (auto& audio)
                                  {
                                      addBand (audio, 200, 400, -18, 0, 16);
                                      addBand (audio, 1500, 3000, -20, 0, 16);
                                  });
    const auto before = song.masking().at ("findings");
    INFO (before.dump (1));
    REQUIRE (before.size() == 1);
    CHECK_THAT (before.at (0).at ("lowHz").get<double>(), WithinAbs (200.0, 25.0));
    CHECK_THAT (before.at (0).at ("highHz").get<double>(), WithinAbs (400.0, 45.0));

    const std::string group = song.call ("track.group", {{"trackIds", {guitar}}}).at ("group").at ("id");
    for (const auto& channel : {guitar, group})
    {
        const std::string eq =
            song.call ("device.addEffect", {{"trackId", channel}, {"pluginId", "eq"}}).at ("device").at ("id");
        CHECK (song.masking().at ("findings").size() == 1); // still flat
        for (const auto& [parameter, value] :
             std::map<std::string, double>{{"mid1Freq", 283}, {"mid1Gain", -18}, {"mid1Q", 0.5}})
            song.call ("device.setParameter", {{"deviceId", eq}, {"parameterId", parameter}, {"value", value}});
        const auto after = song.masking();
        INFO (after.dump (1));
        CHECK (after.at ("findings").empty());
        song.call ("device.remove", {{"deviceId", eq}});
    }
}

TEST_CASE ("T-150 AC2 the cut that a finding names ends it", "[analysis][commands][masking]")
{
    Song song (16.0);
    const auto pad = song.add ("Pad", [] (auto& audio) { addBand (audio, 200, 800, -18, 0, 16); });
    const auto guitar = song.add ("Guitar", [] (auto& audio) { addBand (audio, 200, 400, -22, 0, 16); });
    const auto finding = song.masking().at ("findings").at (0);
    INFO (finding.dump (1));
    CHECK (finding.at ("hiddenTrackId") == guitar);
    const auto text = finding.at ("description").get<std::string>();
    const auto by = text.find ("\"Guitar\" by about ");
    REQUIRE (by != std::string::npos);
    const auto cut = std::stod (text.substr (by + 18));
    CHECK (cut < 12.0);
    song.call ("mixer.setVolume", {{"trackId", guitar}, {"volumeDb", -cut}});
    CHECK (song.masking().at ("findings").empty());
}

TEST_CASE ("T-150 a bass that is ducked under the kick is no finding", "[analysis][commands][masking]")
{
    Song song (16.0);
    const auto kick = song.add ("Kick",
                                [] (auto& audio)
                                {
                                    addBand (audio, 60, 100, -8, 0, 16);
                                    makeHits (audio, 0.1);
                                });
    const auto bass = song.add ("Bass", [] (auto& audio) { addBand (audio, 60, 100, -14, 0, 16); });
    REQUIRE (song.masking().at ("findings").size() == 1);

    const std::string compressor =
        song.call ("device.addEffect", {{"trackId", bass}, {"pluginId", "compressor"}}).at ("device").at ("id");
    song.call ("device.setSidechain", {{"deviceId", compressor}, {"sourceTrackId", kick}});
    for (const auto& [parameter, value] :
         std::map<std::string, double>{{"threshold", -45}, {"ratio", 20}, {"attack", 1}, {"release", 60}})
        song.call ("device.setParameter", {{"deviceId", compressor}, {"parameterId", parameter}, {"value", value}});
    const auto ducked = song.masking();
    INFO (ducked.dump (1));
    CHECK (ducked.at ("findings").empty());
}

TEST_CASE ("T-150 a mix in which every part has its place has no finding, a muddy one has the right ones first",
           "[analysis][commands][masking]")
{
    // Harmonic sounds with a falling spectrum, as instruments have, playing patterns: 8 bars at 120 BPM.
    const auto addNote = [] (std::vector<float>& audio, double hz, double startBeat, double lengthBeats, double levelDb,
                             int partials, double fallPerPartial)
    {
        const auto first = static_cast<std::size_t> (startBeat * secondsPerBeat * rate);
        const auto length = static_cast<std::size_t> (lengthBeats * secondsPerBeat * rate);
        for (int p = 1; p <= partials; ++p)
        {
            const auto gain = std::pow (10.0, levelDb / 20.0) / std::pow (p, fallPerPartial);
            const auto step = 2.0 * std::numbers::pi * hz * p / rate;
            for (std::size_t n = 0; n < length && first + n < audio.size(); ++n)
            {
                const auto t = static_cast<double> (n) / rate;
                const auto fade = std::min ({1.0, t / 0.005, static_cast<double> (length - n) / rate / 0.02});
                audio[first + n] += static_cast<float> (gain * fade * std::sin (step * static_cast<double> (n) + p));
            }
        }
    };
    const std::vector<double> roots{55.0, 43.65, 65.41, 49.0}; // A F C G, one per bar

    Song song (32.0);
    song.add ("Kick",
              [&] (auto& audio)
              {
                  for (double beat = 0; beat < 32; beat += 1)
                      addNote (audio, 52, beat, 0.35, -8, 3, 2.0);
                  makeHits (audio, 0.09);
              });
    song.add ("Bass",
              [&] (auto& audio)
              {
                  for (std::size_t bar = 0; bar < 8; ++bar) // off the beat
                      for (int step = 0; step < 4; ++step)
                          addNote (audio, roots[bar % 4] * 2, static_cast<double> (bar) * 4 + step + 0.5, 0.45, -16, 6,
                                   1.5);
              });
    song.add ("Hi-hat",
              [&] (auto& audio)
              {
                  addBand (audio, 7000, 14000, -26, 0, 32);
                  makeHits (audio, 0.03, 0.5);
              });
    song.add ("Lead",
              [&] (auto& audio)
              {
                  for (std::size_t bar = 0; bar < 8; ++bar)
                      for (int step = 0; step < 2; ++step)
                          addNote (audio, roots[bar % 4] * (step == 0 ? 16 : 18),
                                   static_cast<double> (bar) * 4 + step * 2, 1.8, -18, 4, 1.2);
              });
    const auto chords = [&] (double octave, double levelDb)
    {
        return [&, octave, levelDb] (std::vector<float>& audio)
        {
            for (std::size_t bar = 0; bar < 8; ++bar)
                for (const auto interval : {1.0, 1.25, 1.5})
                    addNote (audio, roots[bar % 4] * octave * interval, static_cast<double> (bar) * 4, 3.9, levelDb, 6,
                             1.5);
        };
    };
    song.add ("Pad", chords (4, -24));
    const auto clean = song.masking();
    INFO (clean.dump (1));
    CHECK (clean.at ("findings").empty());

    const auto guitar = song.add ("Guitar", chords (4, -26)); // the same chords in the same octave
    const auto muddy = song.masking();
    INFO (muddy.dump (1));
    REQUIRE (!muddy.at ("findings").empty());
    CHECK (muddy.at ("findings").at (0).at ("hiddenTrackId") == guitar);
    for (const auto& finding : muddy.at ("findings"))
    {
        const auto text = finding.at ("description").get<std::string>();
        CHECK (text.find ("Pad") != std::string::npos);
    }
}

TEST_CASE ("T-150 muted tracks are left out, solo is ignored, one track is compared with all others",
           "[analysis][commands][masking]")
{
    BassAndKick song;
    song.call ("track.setSolo", {{"trackId", song.hat}, {"soloed", true}});
    CHECK (song.masking().at ("findings").size() == 1);
    CHECK (song.masking ({{"trackIds", {song.bass}}}).at ("findings").size() == 1);
    CHECK (song.masking ({{"trackIds", {song.keys}}}).at ("findings").empty());
    CHECK (song.masking ({{"trackIds", {song.bass, song.hat}}}).at ("findings").empty());

    const std::string group = song.call ("track.group", {{"trackIds", {song.kick, song.hat}}}).at ("group").at ("id");
    // The group as one sound, and not against what is in it.
    const auto grouped = song.masking ({{"trackIds", {group}}});
    CHECK (grouped.at ("findings").size() == 1);
    CHECK (grouped.at ("comparedTrackIds").size() == 3);
    CHECK (song.masking ({{"trackIds", {group, song.kick}}}).at ("findings").empty());

    song.call ("track.setMute", {{"trackId", group}, {"muted", true}});
    const auto muted = song.masking();
    CHECK (muted.at ("findings").empty());
    CHECK (muted.at ("skippedTracks") ==
           json::array ({{{"trackId", song.kick}, {"reason", "muted"}}, {{"trackId", song.hat}, {"reason", "muted"}}}));
    // Only one left.
    const auto alone = song.masking ({{"trackIds", {song.kick, song.bass}}});
    CHECK (alone.at ("description").get<std::string>().rfind ("Nothing to compare", 0) == 0);
}

TEST_CASE ("T-150 the profile shows the overlap of two tracks per frequency", "[analysis][commands][masking]")
{
    Song song (8.0);
    const auto a = song.add ("A", [] (auto& audio) { addBand (audio, 200, 400, -20, 0, 8); });
    const auto b = song.add ("B", [] (auto& audio) { addBand (audio, 200, 1600, -14, 0, 8); });
    const auto profile = song.masking ({{"trackIds", {b, a}}, {"perFrequency", true}}).at ("profile");
    const auto frequencies = profile.at ("frequencies").get<std::vector<double>>();
    const auto overlap = profile.at ("overlap").get<std::vector<double>>();
    REQUIRE (frequencies.size() == 240);
    REQUIRE (overlap.size() == 240);
    CHECK (profile.at ("levels").at (0).at ("trackId") == b);
    for (std::size_t i = 0; i < frequencies.size(); ++i)
    {
        INFO (frequencies[i] << " Hz: " << overlap[i]);
        if (frequencies[i] > 210 && frequencies[i] < 380)
            CHECK (overlap[i] > 0.5);
        if (frequencies[i] < 150 || frequencies[i] > 520)
            CHECK (overlap[i] < 0.1);
    }
    const auto levels = profile.at ("levels").at (1).at ("levelsDb").get<std::vector<double>>();
    CHECK (levels.at (90) > -45.0); // 270 Hz
    CHECK (levels.at (180) < -80.0);
}

TEST_CASE ("T-150 wrong arguments of analysis.masking are refused", "[analysis][commands][masking]")
{
    Song song (8.0);
    const auto a = song.add ("A", [] (auto& audio) { addBand (audio, 200, 400, -20, 0, 8); });
    const std::string bus = song.call ("track.create", {{"kind", "return"}}).at ("track").at ("id");
    CHECK (song.refusal ({{"trackIds", {"nope"}}}).find ("no track has the id") != std::string::npos);
    CHECK (song.refusal ({{"trackIds", {a, bus}}}).find ("return track") != std::string::npos);
    CHECK (song.refusal ({{"trackIds", json::array()}}).find ("at least one") != std::string::npos);
    CHECK (song.refusal ({{"start", 0}, {"end", 0.5}}).find ("shorter than 1 s") != std::string::npos);
    CHECK (song.refusal ({{"start", 0}, {"end", 700}}).find ("at most 300 s") != std::string::npos);
    CHECK (song.refusal ({{"trackIds", {a}}, {"perFrequency", true}}).find ("exactly two") != std::string::npos);
}

TEST_CASE ("T-150 the EQ panel calculates the masking of a moment as the engine does", "[analysis][masking]")
{
    using namespace vibe::analysis;
    const auto frequencies = LiveSpectrum::frequencies();
    const auto spectrum = [&] (double lowHz, double highHz, double levelDb, double slope)
    {
        json values = json::array();
        for (std::size_t i = 0; i < frequencies.size(); ++i)
        {
            const auto octaves =
                std::max ({0.0, std::log2 (lowHz / frequencies[i]), std::log2 (frequencies[i] / highHz)});
            values.push_back (std::round (10.0 * std::max (-160.0, levelDb - slope * octaves -
                                                                       static_cast<double> (i * 7 % 5) * 0.4)) /
                              10.0);
        }
        return values;
    };
    struct Case
    {
        const char* name;
        json a;
        json b;
        double louderDb = 0.0;
        double secondsAgo = 0.0;
    };
    const std::vector<Case> inputs{
        {"shared 200-400 Hz", spectrum (200, 400, -30, 60), spectrum (200, 400, -32, 60)},
        {"after a cut of 12 dB", spectrum (200, 400, -30, 60), spectrum (200, 400, -44, 60)},
        {"partly shared", spectrum (100, 1000, -24, 12), spectrum (600, 5000, -30, 9)},
        {"the end of both sounds", spectrum (200, 400, -40, 60), spectrum (200, 400, -40, 60), 24.0, 1.0},
        {"too quiet", spectrum (200, 400, -75, 60), spectrum (200, 400, -75, 60)},
        {"silence", spectrum (200, 400, -30, 60), json (std::vector<double> (240, -160.0))},
    };
    json cases = json::array();
    for (const auto& input : inputs)
    {
        const auto measure = [&input] (const json& values)
        {
            const auto now = values.get<std::vector<double>>();
            auto before = now;
            for (auto& level : before)
                level += input.louderDb;
            MaskingReference reference;
            reference.update (maskingLevels (before), 0.0);
            auto levels = maskingLevels (now);
            auto prominence = maskingProminence (levels, reference.update (levels, input.secondsAgo));
            return std::pair{std::move (levels), std::move (prominence)};
        };
        const auto [levelsA, prominenceA] = measure (input.a);
        const auto [levelsB, prominenceB] = measure (input.b);
        std::vector<float> overlap;
        json rounded = json::array();
        for (std::size_t i = 0; i < frequencies.size(); ++i)
        {
            overlap.push_back (maskingOverlap (levelsA[i], prominenceA[i], levelsB[i], prominenceB[i]));
            rounded.push_back (std::round (static_cast<double> (overlap.back()) * 1.0e4) / 1.0e4);
        }
        json areas = json::array();
        for (const auto& area : maskedAreas (overlap))
            areas.push_back ({{"lowHz", std::round (area.lowHz() * 10.0) / 10.0},
                              {"highHz", std::round (area.highHz() * 10.0) / 10.0}});
        cases.push_back ({{"name", input.name},
                          {"a", input.a},
                          {"b", input.b},
                          {"louderDb", input.louderDb},
                          {"secondsAgo", input.secondsAgo},
                          {"overlap", rounded},
                          {"areas", areas}});
    }
    vibe::test::checkMeasurementTable ("masking-table.json", {{"cases", cases}}, "overlap", 0.001);
}

TEST_CASE ("T-150 AC3 16 tracks of 3 minutes are compared in under 60 s", "[analysis][commands][masking]")
{
    // The worst case for the comparison: every track sounds all the time, and every pair hides each other everywhere.
    // Audio clips, because the time that instruments and effects take in a debug build says nothing about the
    // comparison; docs/decisions/T-150.md has the times of a release build with a synth and effects on every track.
    Song song (360.0); // 180 s
    std::mt19937 random (150);
    std::uniform_real_distribution<float> value (-0.1f, 0.1f);
    std::vector<float> noise (static_cast<std::size_t> (4.0 * rate));
    for (auto& sample : noise)
        sample = value (random);
    std::vector<std::string> tracks{song.add ("Part 1",
                                              [&noise] (auto& audio)
                                              {
                                                  for (std::size_t n = 0; n < audio.size(); ++n)
                                                      audio[n] = noise[n % noise.size()];
                                              })};
    while (tracks.size() < 16)
        tracks.push_back (
            song.call ("track.duplicate", {{"trackIds", {tracks.front()}}}).at ("tracks").at (0).at ("id"));

    const auto begin = std::chrono::steady_clock::now();
    const auto result = song.masking();
    const auto took = std::chrono::duration<double> (std::chrono::steady_clock::now() - begin).count();
    std::cout << "T-150 AC3: 16 tracks, 180 s: " << took << " s\n";
    CHECK (result.at ("comparedTrackIds").size() == 16);
    CHECK_THAT (result.at ("end").get<double>(), WithinAbs (360.0, 0.001));
    CHECK (result.at ("findings").size() == 10);
    CHECK (result.at ("omittedFindings").get<int>() >= 110); // 120 pairs
    CHECK (took < 60.0);
}
