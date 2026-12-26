// T-156: notes.split and notes.humanize.
// AC1: splitting leaves start, end, pitch and velocity right and is one undo step for several notes.
// AC2: statistics over 1,000 notes (correlated timing, accents, chords, limits).
// AC3: the same seed repeats exactly, amount 0 changes nothing, a cancelled preview leaves nothing.
// Also: looped clips, overlaps, time signatures, previews next to other commands, playback of a preview.

#include "support/TestEngine.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Humanize.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double beatsPerMillisecond = 0.002; // 120 BPM
constexpr double tolerance = 2.0e-9;

/** Exactly the same number. */
bool same (double a, double b)
{
    return juce::exactlyEqual (a, b);
}

struct Note
{
    std::string id;
    int pitch = 0;
    double start = 0.0;
    double length = 0.0;
    int velocity = 0;

    [[nodiscard]] double end() const { return start + length; }
};

json note (int pitch, double start, double length, int velocity = 90)
{
    return {{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", velocity}};
}

struct Fixture
{
    explicit Fixture (const json& notes, double clipLength = 4.0, double clipStart = 0.0,
                      vibe::AudioDeviceMode device = vibe::AudioDeviceMode::none)
        : engine (device)
        , dispatcher (engine.engine())
    {
        run ("project.new");
        track = run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        clip = run ("clip.createMidi", {{"trackId", track}, {"start", clipStart}, {"length", clipLength}})
                   .at ("clip")
                   .at ("id")
                   .get<std::string>();
        run ("notes.add", {{"clipId", clip}, {"notes", notes}});
        pumpMessageLoop();
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump().substr (0, 500) << " -> "
                                   << result.toJson().dump().substr (0, 1000));
        REQUIRE (result.ok());
        return result.value();
    }

    vibe::commands::CommandError fail (std::string_view method, const json& params, ErrorCode code)
    {
        const auto result = dispatcher.dispatch (method, params);
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == code);
        return result.error();
    }

    json humanize (json params, const std::string& phase = {}, const std::string& id = "h")
    {
        params["clipId"] = clip;
        if (!phase.empty())
            params["gesture"] = {{"id", id}, {"phase", phase}};
        return run ("notes.humanize", params).at ("notes");
    }

    std::vector<Note> notes()
    {
        std::vector<Note> result;
        const auto listed = run ("notes.list", {{"clipId", clip}}).at ("notes");
        for (const auto& item : listed)
            result.push_back (
                {item.at ("id"), item.at ("pitch"), item.at ("start"), item.at ("length"), item.at ("velocity")});
        return result;
    }

    std::map<std::string, Note> byId()
    {
        std::map<std::string, Note> result;
        for (const auto& item : notes())
            result.emplace (item.id, item);
        return result;
    }

    /** Everything a client sees: the project, all notes and the undo history. */
    std::string state()
    {
        return json{{"project", run ("project.get")},
                    {"notes", run ("notes.list", {{"clipId", clip}})},
                    {"history", run ("edit.getHistory")}}
            .dump();
    }

    vibe::test::TestEngine engine;
    CommandDispatcher dispatcher;
    std::string track;
    std::string clip;
};

double mean (const std::vector<double>& values)
{
    double sum = 0.0;
    for (const auto value : values)
        sum += value;
    return sum / static_cast<double> (values.size());
}

double deviation (const std::vector<double>& values)
{
    const auto average = mean (values);
    double sum = 0.0;
    for (const auto value : values)
        sum += (value - average) * (value - average);
    return std::sqrt (sum / static_cast<double> (values.size()));
}

double lagOneCorrelation (const std::vector<double>& values)
{
    const auto average = mean (values);
    double products = 0.0;
    double squares = 0.0;
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        squares += (values[i] - average) * (values[i] - average);
        if (i > 0)
            products += (values[i] - average) * (values[i - 1] - average);
    }
    return products / squares;
}

json sixteenths (int count, double length = 0.2)
{
    auto result = json::array();
    for (int i = 0; i < count; ++i)
        result.push_back (note (60 + (i % 7), i * 0.25, length, 80));
    return result;
}
} // namespace

TEST_CASE ("T-156 AC1 notes.split keeps start, end, pitch and velocity and is one undo step for several notes",
           "[commands][notes]")
{
    Fixture f (json::array (
        {note (60, 0.5, 2.0, 71), note (64, 1.0, 1.0 / 3.0, 72), note (67, 1.25, 1.75, 73), note (72, 3.0, 1.0, 74)}));
    f.run ("notes.update", {{"clipId", f.clip}, {"notes", json::array ({{{"id", "n3"}, {"muted", true}}})}});
    const auto before = f.state();
    const auto old = f.byId();
    constexpr double at = 1.3;

    const auto result = f.run ("notes.split", {{"clipId", f.clip}, {"noteIds", {"n3", "n1", "n3", "n2"}}, {"at", at}});
    CHECK (result.at ("newNoteIds") == json ({"n5", "n6", "n7"}));
    CHECK (result.at ("notes").size() == 6);

    const auto split = f.byId();
    REQUIRE (split.size() == 7);
    for (const auto& [first, second] : std::map<std::string, std::string>{{"n3", "n5"}, {"n1", "n6"}, {"n2", "n7"}})
    {
        INFO (first);
        const auto& a = split.at (first);
        const auto& b = split.at (second);
        CHECK (same (a.start, old.at (first).start));
        CHECK (a.end() == Approx (at).margin (1e-12));
        CHECK (same (b.start, at));
        CHECK (b.end() == Approx (old.at (first).end()).margin (1e-12));
        CHECK (a.pitch == old.at (first).pitch);
        CHECK (b.pitch == old.at (first).pitch);
        CHECK (a.velocity == old.at (first).velocity);
        CHECK (b.velocity == old.at (first).velocity);
    }
    CHECK (same (split.at ("n4").length, 1.0));
    for (const auto& item : result.at ("notes")) // the mute is kept, too
        CHECK (item.at ("muted") == (item.at ("pitch") == 67));

    const auto after = f.state();
    pumpMessageLoop();
    CHECK (f.run ("edit.undo").at ("description") == "notes.split");
    const auto undone = f.byId();
    CHECK (undone.size() == 4);
    CHECK (json::parse (f.state()).at ("notes") == json::parse (before).at ("notes"));
    f.run ("edit.redo");
    CHECK (json::parse (f.state()).at ("notes") == json::parse (after).at ("notes"));
}

TEST_CASE ("T-156 AC1 notes.split refuses a place outside a note and changes nothing", "[commands][notes]")
{
    Fixture f (json::array ({note (60, 0.0, 2.0), note (64, 1.0, 1.0), note (67, 3.0, 4.0)}));
    const auto before = f.state();
    const auto split = [&] (const json& ids, double at)
    { return json{{"clipId", f.clip}, {"noteIds", ids}, {"at", at}}; };

    auto error = f.fail ("notes.split", split ({"n1", "n2"}, 1.0), ErrorCode::invalidParams); // the start of n2
    CHECK (error.data == json ({{"path", "params.at"}, {"noteId", "n2"}}));
    error = f.fail ("notes.split", split ({"n1"}, 2.0), ErrorCode::invalidParams); // its end
    CHECK (error.data.at ("noteId") == "n1");
    error = f.fail ("notes.split", split ({"n3"}, 4.0), ErrorCode::invalidParams); // the clip end
    CHECK (error.data == json ({{"path", "params.at"}}));
    error = f.fail ("notes.split", split ({"n1", "n9"}, 0.5), ErrorCode::noteNotFound);
    CHECK (error.data.at ("noteId") == "n9");
    f.fail ("notes.split", {{"clipId", "nope"}, {"noteIds", {"n1"}}, {"at", 1}}, ErrorCode::clipNotFound);
    f.run ("notes.split", split (json::array(), 1.0));
    CHECK (f.state() == before);

    // In a looped clip the loop end counts.
    f.run ("clip.setLoop", {{"clipId", f.clip}, {"enabled", true}, {"loopStart", 0}, {"loopLength", 1.5}});
    f.fail ("notes.split", split ({"n1"}, 1.75), ErrorCode::invalidParams);
    CHECK (f.run ("notes.split", split ({"n1", "n2"}, 1.25)).at ("notes").size() == 4);
}

TEST_CASE ("T-156 AC2 humanized timing of 1,000 notes has a positive lag-1 correlation and stays within the maximum",
           "[commands][notes][humanize]")
{
    const std::string character = GENERATE ("drums", "keys", "bass", "general");
    CAPTURE (character);
    Fixture f (sixteenths (1000), 250.0);
    const auto old = f.byId();

    for (const int seed : {1, 2, 3, 2147483647})
    {
        CAPTURE (seed);
        CHECK (f.humanize ({{"amount", 1}, {"character", character}, {"seed", seed}}).size() == 1000);
        const auto now = f.notes();
        std::vector<double> offsets;
        std::vector<double> strong;
        std::vector<double> weak;
        for (std::size_t i = 0; i < now.size(); ++i)
        {
            REQUIRE (now[i].id == "n" + std::to_string (i + 1)); // the order stays
            const auto& was = old.at (now[i].id);
            offsets.push_back ((now[i].start - was.start) / beatsPerMillisecond);
            REQUIRE (std::abs (offsets.back()) <= vibe::model::maxHumanizeMilliseconds + tolerance);
            REQUIRE (now[i].start >= 0.0);
            REQUIRE (now[i].end() <= 250.0 + tolerance);
            REQUIRE (std::abs (now[i].velocity - was.velocity) <= vibe::model::maxHumanizeVelocity);
            REQUIRE (std::abs (now[i].length - was.length) <= vibe::model::maxHumanizeLengthPart * 0.2 + tolerance);
            (i % 16 == 0 || i % 16 == 8 ? strong : weak).push_back (now[i].velocity);
        }
        CHECK (lagOneCorrelation (offsets) > 0.3);
        CHECK (deviation (offsets) > 2.0); // it can be heard, and is no constant shift
        CHECK (deviation (offsets) < 15.0);
        CHECK (std::abs (mean (offsets)) < 5.0);
        CHECK (mean (strong) > mean (weak) + 4.0);
        f.run ("edit.undo");
    }
}

TEST_CASE ("T-156 AC2 the notes of humanized chords start apart, also at the clip start and end",
           "[commands][notes][humanize]")
{
    const std::string character = GENERATE ("drums", "keys", "bass", "general");
    CAPTURE (character);
    auto chords = json::array();
    for (int i = 0; i < 250; ++i)
        for (const int pitch : {48, 60, 64, 67})
            chords.push_back (note (pitch, i, 1.0));
    Fixture f (chords, 250.0);
    f.humanize ({{"amount", 1}, {"character", character}});

    std::map<int, std::vector<double>> starts;
    for (const auto& item : f.notes())
    {
        CHECK (item.start >= 0.0);
        CHECK (item.end() <= 250.0 + tolerance);
        starts[(std::stoi (item.id.substr (1)) - 1) / 4].push_back (item.start);
    }
    REQUIRE (starts.size() == 250);
    double spread = 0.0;
    for (auto& [index, chord] : starts)
    {
        CAPTURE (index);
        CHECK (std::set<double> (chord.begin(), chord.end()).size() == 4);
        const auto [first, last] = std::minmax_element (chord.begin(), chord.end());
        CHECK (*last - *first < 0.05); // still one chord
        spread += (*last - *first) / 250.0 / beatsPerMillisecond;
    }
    CHECK (spread > 2.0);
}

TEST_CASE ("T-156 AC2 fast repeats are uneven, slow ones only have accents", "[commands][notes][humanize]")
{
    auto notes = json::array();
    for (int i = 0; i < 400; ++i)
        notes.push_back (note (42, i * 0.25, 0.1, 80));
    Fixture f (notes, 100.0);
    f.humanize ({{"amount", 1}, {"character", "drums"}});
    std::vector<double> odd;
    std::vector<double> even;
    const auto now = f.notes();
    for (std::size_t i = 0; i < now.size(); ++i)
        if (i % 4 == 1 || i % 4 == 2) // no beats
            (i % 2 == 1 ? odd : even).push_back (now[i].velocity);
    CHECK (mean (even) > mean (odd) + 5.0);
    CHECK (deviation (odd) > 1.5);
}

TEST_CASE ("T-156 humanize never makes notes of one pitch overlap or change their order", "[commands][notes][humanize]")
{
    // Legato, very fast, and triplets; a grace note; and a pair that overlaps already.
    auto notes = json::array();
    for (int i = 0; i < 64; ++i)
        notes.push_back (note (60, i * 0.0625, 0.0625));
    for (int i = 0; i < 24; ++i)
        notes.push_back (note (62, 4.0 + i / 6.0, 1.0 / 6.0));
    notes.push_back (note (64, 8.0, 0.05));
    notes.push_back (note (64, 8.05, 1.0));
    notes.push_back (note (65, 9.0, 2.0));
    notes.push_back (note (65, 10.0, 2.0));
    Fixture f (notes, 12.0);
    const auto old = f.notes();

    for (int seed = 0; seed < 30; ++seed)
    {
        CAPTURE (seed);
        const bool onlySome = seed % 2 == 1; // notes that are not humanized stay, and nothing runs into them
        json params{{"amount", 1}, {"character", "keys"}, {"seed", seed}};
        if (onlySome)
        {
            params["noteIds"] = json::array();
            for (std::size_t i = 0; i < old.size(); i += 2)
                params["noteIds"].push_back (old[i].id);
        }
        f.humanize (params);
        const auto now = f.notes();
        for (std::size_t i = 0; i < now.size(); ++i)
        {
            CAPTURE (i);
            REQUIRE (now[i].id == old[i].id);
            REQUIRE (now[i].length > 0.0);
            REQUIRE (now[i].end() <= 12.0 + tolerance);
            if (onlySome && i % 2 == 1)
                REQUIRE ((same (now[i].start, old[i].start) && same (now[i].length, old[i].length) &&
                          now[i].velocity == old[i].velocity));
            if (i > 0 && now[i].pitch == now[i - 1].pitch && now[i].pitch != 65)
                REQUIRE (now[i - 1].end() <= now[i].start + tolerance);
        }
        f.run ("edit.undo");
    }
}

TEST_CASE ("T-156 AC2 accents follow the time signature and the clip's place in the song", "[notes][humanize]")
{
    using vibe::model::metricWeight;
    using Character = vibe::schema::HumanizeCharacter;
    const auto weight = [] (double beat, int numerator, int denominator)
    { return metricWeight ({beat, numerator, denominator}, Character::general); };
    CHECK (weight (0.0, 4, 4) > weight (2.0, 4, 4));
    CHECK (weight (2.0, 4, 4) > weight (1.0, 4, 4));
    CHECK (weight (1.0, 4, 4) > weight (0.5, 4, 4));
    CHECK (weight (0.5, 4, 4) > weight (0.25, 4, 4));
    CHECK (same (weight (2.0 / 3.0, 4, 4), weight (1.0 / 3.0, 4, 4))); // triplets
    CHECK (same (weight (3.97, 4, 4), weight (0.0, 4, 4)));            // a little early
    CHECK (weight (1.5, 6, 8) > weight (1.0, 6, 8));                   // dotted quarters
    CHECK (weight (1.5, 3, 4) < weight (1.0, 3, 4));
    CHECK (same (weight (2.0, 3, 4), weight (1.0, 3, 4)));
    CHECK (weight (0.5, 7, 8) > weight (0.25, 7, 8));

    // Quarter notes in 3/4, in a clip that starts one beat before a bar line: the notes 1, 4, 7 ... are accented.
    auto notes = json::array();
    for (int i = 0; i < 90; ++i)
        notes.push_back (note (60, i, 0.5, 80));
    Fixture f (notes, 90.0, 2.0);
    f.run ("transport.setTimeSignature", {{"numerator", 3}, {"denominator", 4}});
    f.humanize ({{"amount", 1}, {"timing", 0}, {"length", 0}});
    std::array<std::vector<double>, 3> velocities;
    const auto now = f.notes();
    for (std::size_t i = 0; i < now.size(); ++i)
    {
        CHECK (same (now[i].start, static_cast<double> (i))); // timing 0 and length 0 keep both exactly
        CHECK (same (now[i].length, 0.5));
        velocities[i % 3].push_back (now[i].velocity);
    }
    CHECK (mean (velocities[1]) > mean (velocities[0]) + 4.0);
    CHECK (mean (velocities[1]) > mean (velocities[2]) + 4.0);
}

TEST_CASE ("T-156 AC2 the time a note moves does not depend on the tempo", "[commands][notes][humanize]")
{
    Fixture f (json::array ({note (60, 1, 0.5), note (62, 2, 0.5), note (64, 3, 0.5)}));
    f.humanize ({{"amount", 1}});
    const auto at120 = f.notes();
    f.run ("edit.undo");
    f.run ("transport.setTempo", {{"tempoBpm", 60}});
    f.humanize ({{"amount", 1}});
    const auto at60 = f.notes();
    for (std::size_t i = 0; i < 3; ++i)
    {
        const auto beat = static_cast<double> (i + 1);
        CHECK_FALSE (same (at120[i].start, beat));
        CHECK (at60[i].start - beat == Approx ((at120[i].start - beat) / 2.0).margin (1e-8));
    }
}

TEST_CASE ("T-156 AC3 the same seed repeats exactly, another seed does not, and amount 0 changes nothing",
           "[commands][notes][humanize]")
{
    Fixture f (sixteenths (64), 16.0);
    pumpMessageLoop();
    const auto before = f.state();

    for (const json& nothing :
         {json{{"amount", 0}}, json{{"timing", 0}, {"velocity", 0}, {"length", 0}}, json{{"noteIds", json::array()}}})
    {
        f.humanize (nothing);
        CHECK (f.state() == before); // also no undo step
    }

    const auto one = f.humanize ({{"amount", 0.7}, {"seed", 5}});
    CHECK (one != json::parse (before).at ("notes").at ("notes"));
    CHECK (f.run ("edit.undo").at ("description") == "notes.humanize");
    CHECK (json::parse (f.state()).at ("notes") == json::parse (before).at ("notes"));
    CHECK (f.humanize ({{"amount", 0.7}, {"seed", 5}}) == one);
    f.run ("edit.undo");
    CHECK (f.humanize ({{"amount", 0.7}, {"seed", 6}}) != one);
    f.run ("edit.undo");

    // Another clip with the same notes, whose ids are others.
    f.run ("notes.remove", {{"clipId", f.clip}, {"noteIds", {"n1"}}});
    f.run ("notes.add", {{"clipId", f.clip}, {"notes", json::array ({note (60, 0, 0.2, 80)})}});
    f.humanize ({{"amount", 0.7}, {"seed", 5}});
    const auto now = f.notes();
    for (std::size_t i = 0; i < now.size(); ++i)
    {
        CHECK (now[i].start == one[i].at ("start"));
        CHECK (now[i].velocity == one[i].at ("velocity"));
        CHECK (now[i].length == one[i].at ("length"));
    }
}

TEST_CASE ("T-156 AC3 the result of a seed is the same on every platform", "[commands][notes][humanize]")
{
    auto notes = sixteenths (64, 0.25);
    for (const int pitch : {36, 48, 55})
        notes.push_back (note (pitch, 4.0, 3.5));
    Fixture f (notes, 16.0);
    f.humanize ({{"amount", 0.8}, {"character", "keys"}, {"seed", 42}});
    std::uint64_t hash = 14695981039346656037ULL;
    for (const auto& item : f.notes())
    {
        char text[128];
        std::snprintf (text, sizeof (text), "%s %.9f %.9f %d;", item.id.c_str(), item.start, item.length,
                       item.velocity);
        for (const char* c = text; *c != 0; ++c)
            hash = (hash ^ static_cast<unsigned char> (*c)) * 1099511628211ULL;
    }
    // Changes only with the algorithm: then every seed that users noted gives another variant.
    CHECK (hash == 0xb21f4e0ecebba625ULL);
}

TEST_CASE ("T-156 AC3 a cancelled preview leaves no change and no undo step", "[commands][notes][humanize]")
{
    Fixture f (sixteenths (64), 16.0);
    f.run ("notes.transpose", {{"clipId", f.clip}, {"semitones", 1}});
    f.run ("edit.undo"); // there is something to redo, which a preview must not drop
    pumpMessageLoop();
    const auto before = f.state();

    const auto first = f.humanize ({{"amount", 1}, {"seed", 1}}, "begin");
    CHECK (f.run ("notes.list", {{"clipId", f.clip}}).at ("notes") == first); // shown to everybody
    CHECK (json::parse (f.state()).at ("history") == json::parse (before).at ("history"));
    const auto second = f.humanize ({{"amount", 1}, {"seed", 2}}, "update");
    CHECK (second != first);
    CHECK (f.humanize ({{"amount", 1}, {"seed", 1}}, "update") == first); // each call starts from the real notes
    pumpMessageLoop();
    f.humanize ({{"amount", 0}}, "end");
    CHECK (f.state() == before);
    pumpMessageLoop();
    CHECK (f.state() == before);
    CHECK (f.run ("edit.redo").at ("description") == "notes.transpose");
}

TEST_CASE ("T-156 AC3 a confirmed preview is the ordinary change and one undo step", "[commands][notes][humanize]")
{
    Fixture f (sixteenths (64), 16.0);
    const auto before = f.run ("notes.list", {{"clipId", f.clip}});
    const auto plain = f.humanize ({{"amount", 1}, {"seed", 3}});
    f.run ("edit.undo");

    f.humanize ({{"amount", 1}, {"seed", 1}}, "begin");
    CHECK (f.humanize ({{"amount", 1}, {"seed", 3}}, "end") == plain);
    CHECK (f.dispatcher.context().previews().empty());
    pumpMessageLoop();
    CHECK (f.run ("edit.undo").at ("description") == "notes.humanize");
    CHECK (f.run ("notes.list", {{"clipId", f.clip}}) == before);
    CHECK (f.run ("edit.undo").at ("description") == "notes.add");
}

TEST_CASE ("T-156 AC3 other commands during a preview neither store it nor end it", "[commands][notes][humanize]")
{
    Fixture f (sixteenths (16), 4.0);
    const auto list = [&] { return f.run ("notes.list", {{"clipId", f.clip}}).at ("notes"); };
    const auto original = list();
    const json settings{{"amount", 1}, {"seed", 9}};
    const auto shown = f.humanize (settings, "begin");

    // An edit of another object: its step holds nothing of the preview.
    f.run ("mixer.setVolume", {{"trackId", f.track}, {"volumeDb", -6}});
    CHECK (list() == shown);
    CHECK (f.run ("edit.undo").at ("description") == "mixer.setVolume");
    CHECK (f.run ("edit.undo").at ("description") == "notes.add"); // nothing in between
    f.run ("edit.redo");
    f.run ("edit.redo");
    CHECK (list() == shown);

    // An edit of the notes, and its undo while the preview goes on.
    f.run ("notes.transpose", {{"clipId", f.clip}, {"semitones", 12}});
    f.run ("notes.remove", {{"clipId", f.clip}, {"noteIds", {"n16"}}});
    CHECK (list().size() == 15);
    CHECK (list()[1].at ("start") != original[1].at ("start"));
    f.run ("edit.undo");
    f.run ("edit.undo");
    CHECK (list() == shown);

    // The whole clip goes and comes back.
    f.run ("clip.delete", {{"clipId", f.clip}});
    f.run ("edit.undo");
    CHECK (list() == shown);

    // A saved project does not have it.
    const auto folder = f.engine.tempDir().file ("Preview.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    CHECK (list() == shown);
    CHECK (f.run ("project.get").at ("dirty") == false);

    // Another preview on top of it: ending the first one keeps the second.
    f.humanize ({{"amount", 1}, {"seed", 10}}, "begin", "other");
    f.humanize ({{"amount", 0}}, "end");
    f.humanize ({{"amount", 0}}, "end", "other");
    CHECK (list() == original);
    CHECK (f.run ("project.get").at ("dirty") == false);

    // Replaced project: the rest of the preview does nothing.
    f.humanize (settings, "begin");
    f.run ("project.open", {{"path", folder}});
    CHECK (list() == original);
    f.humanize (settings, "update");
    f.humanize (settings, "end");
    CHECK (list() == original);
    CHECK (f.run ("edit.getHistory").at ("canUndo") == false);
}

TEST_CASE ("T-156 AC3 a preview can be cancelled after one of its notes was removed", "[commands][notes][humanize]")
{
    Fixture f (sixteenths (4), 4.0);
    const auto original = f.run ("notes.list", {{"clipId", f.clip}});
    const auto notes = [&] { return f.run ("notes.list", {{"clipId", f.clip}}); };
    const json settings{{"amount", 1}, {"seed", 1}, {"noteIds", {"n2", "n3"}}};
    f.humanize (settings, "begin");
    f.run ("notes.remove", {{"clipId", f.clip}, {"noteIds", {"n3"}}});
    auto left = original;
    left.at ("notes").erase (2);
    const auto shown = notes();
    REQUIRE (shown != left);

    auto params = settings;
    params["clipId"] = f.clip;
    SECTION ("cancelled")
    {
        params["amount"] = 0;
        CHECK (f.humanize (params, "end").size() == 1);
    }
    SECTION ("a repeated call keeps it, other settings fail and leave it as it is, then cancelled")
    {
        CHECK (f.humanize (settings, "update").size() == 1);
        params["seed"] = 2;
        params["gesture"] = {{"id", "h"}, {"phase", "update"}};
        CHECK (f.fail ("notes.humanize", params, ErrorCode::noteNotFound).data.at ("noteId") == "n3");
        CHECK (notes() == shown);
        params["amount"] = 0;
        f.humanize (params, "end");
    }
    SECTION ("confirmed: refused, but the preview is gone")
    {
        params["gesture"] = {{"id", "h"}, {"phase", "end"}};
        CHECK (f.fail ("notes.humanize", params, ErrorCode::noteNotFound).data.at ("noteId") == "n3");
        const auto changes = f.dispatcher.takeEngineChanges(); // project.changed for those who saw it
        REQUIRE (changes.size() == 1);
        CHECK (changes[0].cause == "notes.humanize");
    }
    SECTION ("ended with a wrong parameter")
    {
        params["gesture"] = {{"id", "h"}, {"phase", "end"}};
        params["amount"] = 2;
        f.fail ("notes.humanize", params, ErrorCode::invalidParams);
        CHECK (f.dispatcher.takeEngineChanges().size() == 1);
    }
    CHECK (f.dispatcher.context().previews().empty());
    CHECK (f.dispatcher.takeEngineChanges().empty());
    CHECK (notes() == left);
    CHECK (f.run ("edit.undo").at ("description") == "notes.remove");
    CHECK (notes() == original);
}

TEST_CASE ("T-156 AC3 a preview can be cancelled after its clip was deleted", "[commands][notes][humanize]")
{
    Fixture f (sixteenths (8), 4.0);
    pumpMessageLoop();
    const auto original = f.run ("notes.list", {{"clipId", f.clip}});
    const auto notes = [&] { return f.run ("notes.list", {{"clipId", f.clip}}); };
    const json settings{{"amount", 1}, {"seed", 1}, {"noteIds", {"n2", "n3"}}};
    f.humanize (settings, "begin");
    const auto shown = notes();
    f.run ("clip.delete", {{"clipId", f.clip}});

    SECTION ("cancelled, then the clip is restored")
    {
        CHECK (f.humanize ({{"amount", 0}, {"noteIds", {"n2", "n3"}}}, "end").empty());
        f.run ("edit.undo");
    }
    SECTION ("confirmed: refused, then the clip is restored")
    {
        auto params = settings;
        params["clipId"] = f.clip;
        params["gesture"] = {{"id", "h"}, {"phase", "end"}};
        f.fail ("notes.humanize", params, ErrorCode::clipNotFound);
        f.run ("edit.undo");
    }
    SECTION ("restored while the preview is open, then cancelled")
    {
        CHECK (f.humanize (settings, "update").empty()); // only says that the caller is still there
        f.run ("edit.undo");
        CHECK (notes() == shown);
        f.humanize ({{"amount", 0}}, "end");
    }
    CHECK (f.dispatcher.context().previews().empty());
    CHECK (notes() == original);
    CHECK (f.run ("edit.redo").at ("description") == "clip.delete");
}

TEST_CASE ("T-156 AC3 the calls of a preview do nothing after another project was opened",
           "[commands][notes][humanize]")
{
    Fixture f (sixteenths (8), 4.0);
    const json settings{{"amount", 1}, {"noteIds", {"n2", "n3"}}};
    f.humanize (settings, "begin");
    f.run ("project.new");
    CHECK (f.humanize (settings, "update").empty());
    SECTION ("cancelled")
    {
        CHECK (f.humanize ({{"amount", 0}}, "end").empty());
    }
    SECTION ("confirmed")
    {
        CHECK (f.humanize (settings, "end").empty());
    }
    CHECK (f.run ("edit.getHistory").at ("canUndo") == false);
}

TEST_CASE ("T-156 AC3 an abandoned preview is taken back", "[commands][notes][humanize]")
{
    using namespace std::chrono_literals;
    Fixture f (sixteenths (16), 4.0);
    pumpMessageLoop();
    const auto before = f.state();
    const auto now = std::chrono::steady_clock::now();

    f.dispatcher.context().setCaller (7);
    f.humanize ({{"amount", 1}}, "begin");
    CHECK (f.dispatcher.closeIdleGestures (now + 5min).empty()); // the user listens
    CHECK (f.state() != before);
    CHECK (f.dispatcher.closeIdleGestures (now + 11min) == std::vector<std::string>{"notes.humanize"});
    CHECK (f.state() == before);

    f.humanize ({{"amount", 1}}, "begin");
    CHECK (f.dispatcher.closeGesturesOf (8).empty());
    CHECK (f.dispatcher.closeGesturesOf (7) == std::vector<std::string>{"notes.humanize"});
    CHECK (f.state() == before);
}

TEST_CASE ("T-156 AC3 a preview that is taken back records nothing of another client's open gesture",
           "[commands][notes][humanize][gestures]")
{
    Fixture f (sixteenths (16), 4.0);
    pumpMessageLoop();
    const auto volume = [&f] (double volumeDb, const std::string& phase)
    {
        f.dispatcher.context().setCaller (8);
        f.run ("mixer.setVolume",
               {{"trackId", f.track}, {"volumeDb", volumeDb}, {"gesture", {{"id", "v"}, {"phase", phase}}}});
    };
    const auto undoSteps = [&f]
    { return f.dispatcher.context().project()->undoManager().getUndoDescriptions().size(); };
    const auto before = f.state();
    const auto steps = undoSteps();
    volume (-10, "begin");
    const auto dragged = f.state();
    REQUIRE (dragged != before);
    f.dispatcher.context().setCaller (7);
    f.humanize ({{"amount", 1}}, "begin");
    REQUIRE (f.state() != dragged);

    CHECK (f.dispatcher.closeGesturesOf (7) == std::vector<std::string>{"notes.humanize"});
    CHECK (f.state() == dragged); // the fader is where it was, and the undo history as before

    volume (-20, "update");
    volume (-20, "end");
    CHECK (undoSteps() == steps + 1); // the whole drag is one step
    f.run ("edit.undo");
    const auto start = json::parse (before), undone = json::parse (f.state());
    CHECK (undone.at ("notes") == start.at ("notes"));
    CHECK (undone.at ("project").at ("tracks") == start.at ("project").at ("tracks"));
}

TEST_CASE ("T-156 humanize without noteIds leaves the notes outside a loop alone", "[commands][notes][humanize]")
{
    Fixture f (json::array ({note (60, 0.0, 0.5), note (61, 1.0, 2.5), note (62, 2.0, 1.0), note (63, 3.0, 1.0),
                             note (64, 3.75, 0.25), note (65, 3.9, 1.0), note (66, 4.0, 0.5), note (67, 6.0, 0.5)}),
               8.0);
    const auto original = f.byId();
    const auto loop = [&] (bool on)
    {
        json params{{"clipId", f.clip}, {"enabled", on}};
        if (on)
            params.update ({{"loopStart", 2}, {"loopLength", 2}});
        f.run ("clip.setLoop", params);
    };
    loop (true);

    for (int seed = 0; seed < 20; ++seed)
    {
        CAPTURE (seed);
        CHECK (f.humanize ({{"amount", 1}, {"seed", seed}}).size() == 5);
        const auto now = f.byId();
        for (const auto* hidden : {"n1", "n7", "n8"})
        {
            CHECK (same (now.at (hidden).start, original.at (hidden).start));
            CHECK (same (now.at (hidden).length, original.at (hidden).length));
            CHECK (now.at (hidden).velocity == original.at (hidden).velocity);
        }
        CHECK (now.at ("n2").start < 2.0); // before the loop, but it lasts into it
        for (const auto* inside : {"n3", "n4", "n5", "n6"})
        {
            CHECK (now.at (inside).start >= 2.0);
            CHECK (now.at (inside).start < 4.0);
        }
        CHECK (now.at ("n4").end() <= 4.0 + tolerance);
        CHECK (now.at ("n5").end() <= 4.0 + tolerance);
        f.run ("edit.undo");
    }

    // Named notes change also there.
    f.humanize ({{"amount", 1}, {"noteIds", {"n8"}}});
    CHECK_FALSE (same (f.byId().at ("n8").start, 6.0));
    f.run ("edit.undo");

    // Without a loop: the notes behind the clip end.
    f.run ("edit.undo");
    f.run ("clip.resize", {{"clipId", f.clip}, {"length", 5}});
    CHECK (f.humanize ({{"amount", 1}}).size() == 7);
    CHECK (same (f.byId().at ("n8").start, 6.0));
}

TEST_CASE ("T-156 humanize rejects wrong parameters and changes nothing", "[commands][notes][humanize]")
{
    Fixture f (sixteenths (4), 4.0);
    const auto before = f.state();
    const auto bad = [&] (const char* name, const json& value)
    {
        const auto error = f.fail ("notes.humanize", {{"clipId", f.clip}, {name, value}}, ErrorCode::invalidParams);
        CHECK (error.data.at ("path") == std::string ("params.") + name);
    };
    bad ("amount", 1.1);
    bad ("timing", -0.1);
    bad ("velocity", 2);
    bad ("length", 2);
    bad ("character", "violin");
    bad ("seed", -1);
    bad ("seed", 1.5);
    CHECK (f.fail ("notes.humanize", {{"clipId", f.clip}, {"noteIds", {"n1", "x"}}}, ErrorCode::noteNotFound)
               .data.at ("noteId") == "x");
    f.fail ("notes.humanize", {{"clipId", "nope"}}, ErrorCode::clipNotFound);
    f.fail ("notes.humanize", {{"clipId", f.clip}, {"gesture", {{"id", ""}, {"phase", "begin"}}}},
            ErrorCode::invalidParams);
    CHECK (f.state() == before);

    // One id is one preview: of one clip.
    const auto other = f.run ("clip.createMidi", {{"trackId", f.track}, {"start", 8}, {"length", 4}})
                           .at ("clip")
                           .at ("id")
                           .get<std::string>();
    f.humanize ({}, "begin");
    f.fail ("notes.humanize", {{"clipId", other}, {"gesture", {{"id", "h"}, {"phase", "update"}}}},
            ErrorCode::invalidParams);
    f.humanize ({{"amount", 0}}, "end");
}

namespace
{
/** The highest sample since the last take(). Audio thread: no allocation, locks or I/O. */
class PeakTap final : public vibe::audio::OutputTap
{
public:
    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        auto highest = peak.load (std::memory_order_relaxed);
        for (int ch = 0; ch < numChannels; ++ch)
            for (int i = 0; i < numSamples; ++i)
                highest = std::max (highest, std::abs (channels[ch][i]));
        peak.store (highest, std::memory_order_relaxed);
    }

    float take() noexcept { return peak.exchange (0.0f, std::memory_order_relaxed); }

private:
    std::atomic<float> peak{0.0f};
};
} // namespace

TEST_CASE ("T-156 AC3 a preview is heard during playback, and no more after it is cancelled",
           "[commands][notes][humanize][playback]")
{
    // One note on the bar line: humanizing accents it. The song loop repeats it every second.
    Fixture f (json::array ({note (60, 0.0, 1.0, 40)}), 4.0, 0.0, vibe::AudioDeviceMode::nullRealtime);
    f.run ("device.addInstrument", {{"trackId", f.track}, {"pluginId", "synth"}});
    f.run ("transport.setTempo", {{"tempoBpm", 240}});
    f.run ("transport.setLoop", {{"enabled", true}, {"start", 0}, {"length", 4}});

    auto* device =
        vibe::audio::asNullRealtimeDevice (f.engine.engine().getDeviceManager().deviceManager.getCurrentAudioDevice());
    REQUIRE (device != nullptr);
    PeakTap tap;
    device->setOutputTap (&tap);
    const auto heard = [&]
    {
        pumpMessageLoop (300); // the new notes reach the playback, the old ones end
        (void)tap.take();
        pumpMessageLoop (1500);
        return tap.take();
    };

    f.run ("transport.play");
    const auto before = heard();
    const json settings{{"amount", 1}, {"timing", 0}, {"length", 0}};
    const auto velocity = f.humanize (settings, "begin").at (0).at ("velocity").get<int>();
    const auto during = heard();
    f.humanize ({{"amount", 0}}, "end");
    const auto after = heard();
    device->setOutputTap (nullptr);
    f.run ("transport.stop");

    CAPTURE (before, during, after, velocity);
    REQUIRE (velocity > 45);
    CHECK (before > 0.001f);
    CHECK (during > before * 1.08f);
    CHECK (after == Approx (before).epsilon (0.03));
}
