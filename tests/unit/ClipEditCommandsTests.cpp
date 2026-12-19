// T-020: clip.duplicate / clip.split / clip.update.
// AC1: each command changes project.get and notes.list as its schema specifies (one test per command).
// AC2: splitting a 4-beat clip at beat 2 yields two 2-beat clips whose notes together equal the original notes
//      (a note crossing the split is shortened in the first clip and not duplicated).
// AC3: each command is undoable (one undo step). The generic undo table in CommandDispatcherTests.cpp
//      (T-005 AC3) covers the same commands as well.

#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <memory>
#include <regex>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

CommandResult callExpectingError (CommandDispatcher& dispatcher, std::string_view method, const json& params,
                                  ErrorCode expected)
{
    auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    return result;
}

std::string projectJson (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").dump();
}

json clipsOf (CommandDispatcher& dispatcher, int trackIndex)
{
    return call (dispatcher, "project.get").at ("tracks").at (static_cast<std::size_t> (trackIndex)).at ("clips");
}

json notesOf (CommandDispatcher& dispatcher, const std::string& clipId)
{
    return call (dispatcher, "notes.list", {{"clipId", clipId}}).at ("notes");
}

std::string createTrack (CommandDispatcher& dispatcher, const std::string& kind, const std::string& name)
{
    return call (dispatcher, "track.create", {{"kind", kind}, {"name", name}})
        .at ("track")
        .at ("id")
        .get<std::string>();
}

json createClip (CommandDispatcher& dispatcher, const std::string& trackId, double start, double length)
{
    return call (dispatcher, "clip.createMidi", {{"trackId", trackId}, {"start", start}, {"length", length}})
        .at ("clip");
}

json note (int pitch, double start, double length, int velocity)
{
    return {{"pitch", pitch}, {"start", start}, {"length", length}, {"velocity", velocity}};
}

/** `notes` without their ids (to compare note content across clips, where ids are renumbered). */
json withoutIds (json notes)
{
    for (auto& n : notes)
        n.erase ("id");
    return notes;
}

/** `notes` with start shifted by `delta` beats. */
json shifted (json notes, double delta)
{
    for (auto& n : notes)
        n["start"] = n.at ("start").get<double>() + delta;
    return notes;
}

/** The ids "n1".."n<count>". */
json sequentialIds (std::size_t count)
{
    json ids = json::array();
    for (std::size_t i = 1; i <= count; ++i)
        ids.push_back ("n" + std::to_string (i));
    return ids;
}

json idsOf (const json& notes)
{
    json ids = json::array();
    for (const auto& n : notes)
        ids.push_back (n.at ("id"));
    return ids;
}

/** Everything the clip commands change: project.get plus notes.list of every clip. */
std::string fullState (CommandDispatcher& dispatcher)
{
    auto state = call (dispatcher, "project.get");
    json notes = json::object();
    for (const auto& track : state.at ("tracks"))
        for (const auto& clip : track.at ("clips"))
            notes[clip.at ("id").get<std::string>()] = notesOf (dispatcher, clip.at ("id").get<std::string>());
    return json{{"project", state}, {"notes", notes}}.dump();
}

/** Runs `method`, checks that edit.undo restores project.get and all notes byte-for-byte and edit.redo
    re-applies the change, as one undo step. Pumps the message loop between commands like the RPC server. */
void requireUndoable (CommandDispatcher& dispatcher, std::string_view method, const json& params)
{
    pumpMessageLoop();
    const auto before = fullState (dispatcher);
    call (dispatcher, method, params);
    const auto after = fullState (dispatcher);
    REQUIRE (after != before);
    pumpMessageLoop();

    const auto undo = call (dispatcher, "edit.undo");
    CHECK (undo.at ("applied") == true);
    CHECK (undo.at ("description").get<std::string>() == method);
    CHECK (fullState (dispatcher) == before);
    pumpMessageLoop();
    CHECK (fullState (dispatcher) == before);

    const auto redo = call (dispatcher, "edit.redo");
    CHECK (redo.at ("applied") == true);
    CHECK (redo.at ("description").get<std::string>() == method);
    CHECK (fullState (dispatcher) == after);
    pumpMessageLoop();
    CHECK (fullState (dispatcher) == after);
}

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string midi;
    std::string midi2;
    std::string audio;

    Fixture()
    {
        call (dispatcher, "project.new");
        midi = createTrack (dispatcher, "midi", "Keys");
        midi2 = createTrack (dispatcher, "midi", "Bass");
        audio = createTrack (dispatcher, "audio", "Vox");
        pumpMessageLoop();
    }
};

bool isColorString (const json& value)
{
    static const std::regex pattern ("#[0-9A-F]{6}");
    return value.is_string() && std::regex_match (value.get<std::string>(), pattern);
}

/** Peak absolute sample of the master over the first `seconds` of the project (offline render). */
float renderedPeak (Fixture& f, const juce::String& fileName, double seconds)
{
    vibe::RenderOptions options;
    const auto file = f.testEngine.tempDir().file (fileName);
    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds));
    const auto render = vibe::renderToWav (*f.dispatcher.context().project(), range, file, options);
    INFO (render.error);
    REQUIRE (render.ok);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    REQUIRE (reader != nullptr);
    juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                     static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
    return buffer.getMagnitude (0, buffer.getNumSamples());
}
} // namespace

TEST_CASE ("T-020 AC1 clip.duplicate copies a clip with its notes; project.get and notes.list show the copy",
           "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = call (d, "clip.createMidi", {{"trackId", f.midi}, {"start", 2}, {"length", 6}, {"name", "Riff"}})
                        .at ("clip")
                        .at ("id")
                        .get<std::string>();
    call (d, "notes.add",
          {{"clipId", id}, {"notes", {note (60, 0, 1, 90), note (64, 3.5, 2, 80), note (67, 5, 1, 70)}}});
    call (d, "clip.resize", {{"clipId", id}, {"length", 4}}); // n3 now lies beyond the clip end
    call (d, "notes.remove", {{"clipId", id}, {"noteIds", {"n1"}}});
    call (d, "clip.update", {{"clipId", id}, {"color", "#123456"}, {"muted", true}});
    const auto source = clipsOf (d, 0).at (0);
    const auto sourceNotes = notesOf (d, id);
    REQUIRE (idsOf (sourceNotes) == json ({"n2", "n3"}));

    SECTION ("default: right after the source on the same track, with all properties and notes")
    {
        const auto copy = call (d, "clip.duplicate", {{"clipId", id}}).at ("clip");
        CHECK (copy.at ("id") != id);
        CHECK (copy.at ("trackId") == f.midi);
        CHECK (copy.at ("kind") == "midi");
        CHECK (copy.at ("name") == "Riff");
        CHECK (copy.at ("start") == 6.0);
        CHECK (copy.at ("length") == 4.0);
        CHECK (copy.at ("color") == "#123456");
        CHECK (copy.at ("muted") == true);
        CHECK (copy.at ("noteCount") == 2);
        CHECK (copy.at ("notesHash") != source.at ("notesHash")); // the ids differ

        // project.get: source unchanged, copy after it.
        CHECK (clipsOf (d, 0) == json::array ({source, copy}));

        // notes.list: same notes (incl. the one beyond the clip end) with new ids n1, n2, ...
        const auto copyNotes = notesOf (d, copy.at ("id").get<std::string>());
        CHECK (withoutIds (copyNotes) == withoutIds (sourceNotes));
        CHECK (idsOf (copyNotes) == sequentialIds (2));
        CHECK (notesOf (d, id) == sourceNotes);

        // The copy's next note id continues after its own notes.
        CHECK (call (d, "notes.add", {{"clipId", copy.at ("id")}, {"notes", {note (40, 0, 1, 100)}}}).at ("noteIds") ==
               json ({"n3"}));

        // Duplicating the copy puts the next copy right after it.
        const auto copy2 = call (d, "clip.duplicate", {{"clipId", copy.at ("id")}}).at ("clip");
        CHECK (copy2.at ("start") == 10.0);
    }

    SECTION ("to another MIDI track and position")
    {
        const auto copy =
            call (d, "clip.duplicate", {{"clipId", id}, {"trackId", f.midi2}, {"start", 0.5}}).at ("clip");
        CHECK (copy.at ("trackId") == f.midi2);
        CHECK (copy.at ("start") == 0.5);
        CHECK (copy.at ("length") == 4.0);
        CHECK (copy.at ("color") == "#123456");
        CHECK (clipsOf (d, 0) == json::array ({source}));
        CHECK (clipsOf (d, 1) == json::array ({copy}));
        CHECK (withoutIds (notesOf (d, copy.at ("id").get<std::string>())) == withoutIds (sourceNotes));

        // Only start given: same track.
        const auto later = call (d, "clip.duplicate", {{"clipId", id}, {"start", 20}}).at ("clip");
        CHECK (later.at ("trackId") == f.midi);
        CHECK (later.at ("start") == 20.0);
    }

    SECTION ("a clip with the default colour keeps it on another track")
    {
        const auto plain = createClip (d, f.midi, 40, 1);
        call (d, "clip.update", {{"clipId", plain.at ("id")}, {"color", "#00FF00"}});
        const auto copy =
            call (d, "clip.duplicate", {{"clipId", plain.at ("id")}, {"trackId", f.midi2}, {"start", 0}}).at ("clip");
        CHECK (copy.at ("color") == "#00FF00");
    }

    SECTION ("errors change nothing")
    {
        const auto blocker = createClip (d, f.midi, 7, 1);
        const auto before = projectJson (d);

        auto r = callExpectingError (d, "clip.duplicate", {{"clipId", id}}, ErrorCode::clipOverlap);
        CHECK (r.error().data.at ("clipId") == blocker.at ("id"));
        r = callExpectingError (d, "clip.duplicate", {{"clipId", id}, {"start", 0}}, ErrorCode::clipOverlap);
        CHECK (r.error().data.at ("clipId") == id); // a copy may not overlap its source either
        r = callExpectingError (d, "clip.duplicate", {{"clipId", id}, {"trackId", f.audio}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.trackId");
        callExpectingError (d, "clip.duplicate", {{"clipId", id}, {"trackId", "nope"}}, ErrorCode::trackNotFound);
        callExpectingError (d, "clip.duplicate", {{"clipId", "nope"}}, ErrorCode::clipNotFound);
        callExpectingError (d, "clip.duplicate", {{"clipId", id}, {"start", -1}}, ErrorCode::invalidParams);
        r = callExpectingError (d, "clip.duplicate", {{"clipId", id}, {"start", 1e12}}, ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.start");
        CHECK (projectJson (d) == before);
    }
}

TEST_CASE ("T-020 AC1 clip.split divides a clip and its notes at a song position", "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = call (d, "clip.createMidi", {{"trackId", f.midi}, {"start", 8}, {"length", 8}, {"name", "Pad"}})
                        .at ("clip")
                        .at ("id")
                        .get<std::string>();
    // n1 before, n2 crossing, n3 exactly at the split, n4 after, n5 beyond the clip end, n6 ends at the split.
    call (d, "notes.add",
          {{"clipId", id},
           {"notes",
            {note (60, 0, 1, 90), note (62, 1.5, 2, 91), note (64, 2.5, 0.5, 92), note (65, 4, 1.5, 93),
             note (67, 7, 1, 94), note (59, 1, 1.5, 95)}}});
    call (d, "clip.resize", {{"clipId", id}, {"length", 6}}); // n5 now lies beyond the clip end
    call (d, "clip.update", {{"clipId", id}, {"color", "#ABCDEF"}, {"muted", true}});
    const auto next = createClip (d, f.midi, 14, 2); // touches the end
    const auto original = notesOf (d, id);

    const auto result = call (d, "clip.split", {{"clipId", id}, {"beat", 10.5}}); // 2.5 beats into the clip
    const auto first = result.at ("first");
    const auto second = result.at ("second");

    CHECK (first.at ("id") == id);
    CHECK (first.at ("start") == 8.0);
    CHECK (first.at ("length") == 2.5);
    CHECK (second.at ("id") != id);
    CHECK (second.at ("trackId") == f.midi);
    CHECK (second.at ("start") == 10.5);
    CHECK (second.at ("length") == 3.5);
    for (const auto& part : {first, second})
    {
        CHECK (part.at ("name") == "Pad");
        CHECK (part.at ("color") == "#ABCDEF");
        CHECK (part.at ("muted") == true);
    }
    CHECK (clipsOf (d, 0) == json::array ({first, second, next}));

    // First part: n1, n6 unchanged, n2 shortened to end at the split; ids kept.
    auto expectedFirst = json::array ({original.at (0), original.at (1), original.at (2)});
    REQUIRE (idsOf (expectedFirst) == json ({"n1", "n6", "n2"}));
    expectedFirst.at (2)["length"] = 1.0;
    CHECK (notesOf (d, id) == expectedFirst);
    CHECK (first.at ("noteCount") == 3);

    // Second part: n3, n4, n5 rebased to its start, with new ids n1..n3.
    const auto secondNotes = notesOf (d, second.at ("id").get<std::string>());
    CHECK (idsOf (secondNotes) == sequentialIds (3));
    CHECK (withoutIds (shifted (secondNotes, 2.5)) ==
           withoutIds (json::array ({original.at (3), original.at (4), original.at (5)})));
    CHECK (second.at ("noteCount") == 3);

    // The second part's note ids continue after its own notes.
    CHECK (call (d, "notes.add", {{"clipId", second.at ("id")}, {"notes", {note (40, 0, 1, 100)}}}).at ("noteIds") ==
           json ({"n4"}));

    SECTION ("errors change nothing")
    {
        const auto before = projectJson (d);
        for (const double beat : {8.0, 10.5, 14.0, 3.0, 20.0, 10.5 + 1e-7})
        {
            const auto r =
                callExpectingError (d, "clip.split", {{"clipId", id}, {"beat", beat}}, ErrorCode::invalidParams);
            CHECK (r.error().data.at ("path") == "params.beat");
        }
        callExpectingError (d, "clip.split", {{"clipId", "nope"}, {"beat", 9}}, ErrorCode::clipNotFound);
        callExpectingError (d, "clip.split", {{"clipId", id}}, ErrorCode::invalidParams);
        CHECK (projectJson (d) == before);
    }
}

/** The note with `pitch` in `notes` (REQUIREs exactly one). */
json noteWithPitch (const json& notes, int pitch)
{
    json found;
    int count = 0;
    for (const auto& n : notes)
        if (n.at ("pitch") == pitch)
        {
            found = n;
            ++count;
        }
    INFO ("pitch " << pitch << " in " << notes.dump());
    REQUIRE (count == 1);
    return found;
}

TEST_CASE ("T-020 AC1 clip.split at non-dyadic positions classifies notes at, ending at and crossing the split",
           "[commands][clips]")
{
    // splitInNotes = beat - clipStart is inexact here (8.3 - 8 != 0.3), so exact comparisons misclassify notes.
    struct Case
    {
        double clipStart;
        double beat;
        double inClip;      // beat - clipStart written as a literal (where the notes were placed)
        double endsAtStart; // a note from endsAtStart that ends exactly at inClip
    };
    const auto c = GENERATE (Case{8.0, 8.3, 0.3, 0.1}, Case{8.0, 10.1, 2.1, 1.1}, Case{28.0, 30.1, 2.1, 1.1});
    CAPTURE (c.clipStart, c.beat);

    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, c.clipStart, 4).at ("id").get<std::string>();
    call (d, "notes.add",
          {{"clipId", id},
           {"notes",
            {note (60, c.inClip, 0.5, 100),                           // starts exactly at the split
             note (61, c.endsAtStart, c.inClip - c.endsAtStart, 100), // ends exactly at the split
             note (62, c.endsAtStart, 1.0, 100),                      // crosses the split
             note (63, c.inClip + 1.0, 0.5, 100)}}});                 // after the split

    const auto result = call (d, "clip.split", {{"clipId", id}, {"beat", c.beat}});
    const auto firstNotes = notesOf (d, id);
    const auto secondNotes = notesOf (d, result.at ("second").at ("id").get<std::string>());
    INFO ("first " << firstNotes.dump() << " second " << secondNotes.dump());
    REQUIRE (firstNotes.size() == 2);
    REQUIRE (secondNotes.size() == 2);

    // First part: the note ending at the split is whole, the crossing note ends at the split.
    const auto endsAt = noteWithPitch (firstNotes, 61);
    CHECK (endsAt.at ("start") == c.endsAtStart);
    CHECK (endsAt.at ("length") == c.inClip - c.endsAtStart);
    const auto crossing = noteWithPitch (firstNotes, 62);
    CHECK (crossing.at ("start") == c.endsAtStart);
    CHECK (crossing.at ("length").get<double>() == Catch::Approx (c.inClip - c.endsAtStart).margin (1e-9));

    // Second part: the note at the split starts exactly at 0, the later note is rebased.
    const auto at = noteWithPitch (secondNotes, 60);
    CHECK (at.at ("start") == 0.0);
    CHECK (at.at ("length") == 0.5);
    const auto after = noteWithPitch (secondNotes, 63);
    CHECK (after.at ("start").get<double>() == Catch::Approx (1.0).margin (1e-9));
    CHECK (after.at ("length") == 0.5);
}

TEST_CASE ("T-020 AC2 splitting a 4-beat clip at beat 2 yields two 2-beat clips whose notes equal the original",
           "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();
    call (d, "notes.add",
          {{"clipId", id},
           {"notes",
            {note (60, 0, 1, 100), note (62, 1, 1, 100), note (64, 1.5, 1, 100), // n3 crosses beat 2
             note (65, 2, 1, 100), note (67, 3, 1, 100)}}});
    const auto original = notesOf (d, id);

    const auto result = call (d, "clip.split", {{"clipId", id}, {"beat", 2}});
    const auto first = result.at ("first");
    const auto second = result.at ("second");
    CHECK (first.at ("start") == 0.0);
    CHECK (first.at ("length") == 2.0);
    CHECK (second.at ("start") == 2.0);
    CHECK (second.at ("length") == 2.0);
    CHECK (clipsOf (d, 0) == json::array ({first, second}));

    const auto firstNotes = notesOf (d, id);
    const auto secondNotes = notesOf (d, second.at ("id").get<std::string>());
    CHECK (firstNotes.size() == 3);
    CHECK (secondNotes.size() == 2);

    // Together (second part moved back to song positions) they equal the original notes, with the crossing note
    // shortened to end at the split and not duplicated.
    json together = withoutIds (firstNotes);
    for (const auto& n : withoutIds (shifted (secondNotes, 2.0)))
        together.push_back (n);
    auto expected = withoutIds (original);
    expected.at (2)["length"] = 0.5;
    CHECK (together == expected);
}

TEST_CASE ("T-020 AC1 clip.split and clip.duplicate keep muted notes muted", "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();
    // n1 muted before the split, n2 muted crossing it, n3 unmuted after it, n4 muted after it.
    call (d, "notes.add",
          {{"clipId", id},
           {"notes", {note (60, 0, 1, 100), note (62, 1.5, 1, 100), note (64, 2, 1, 100), note (65, 3, 1, 100)}}});
    call (d, "notes.update",
          {{"clipId", id},
           {"notes",
            {{{"id", "n1"}, {"muted", true}}, {{"id", "n2"}, {"muted", true}}, {{"id", "n4"}, {"muted", true}}}}});
    const auto original = notesOf (d, id);
    REQUIRE (original.at (0).at ("muted") == true);
    REQUIRE (original.at (2).at ("muted") == false);

    auto mutedFlags = [] (const json& notes)
    {
        json flags = json::array();
        for (const auto& n : notes)
            flags.push_back (n.at ("muted"));
        return flags;
    };

    SECTION ("clip.duplicate")
    {
        const auto copy = call (d, "clip.duplicate", {{"clipId", id}}).at ("clip");
        const auto copyNotes = notesOf (d, copy.at ("id").get<std::string>());
        CHECK (mutedFlags (copyNotes) == json ({true, true, false, true}));
        CHECK (withoutIds (copyNotes) == withoutIds (original));
    }

    SECTION ("clip.split")
    {
        const auto result = call (d, "clip.split", {{"clipId", id}, {"beat", 2}});
        const auto firstNotes = notesOf (d, id);
        const auto secondNotes = notesOf (d, result.at ("second").at ("id").get<std::string>());
        CHECK (idsOf (firstNotes) == json ({"n1", "n2"}));
        CHECK (mutedFlags (firstNotes) == json ({true, true})); // the shortened crossing note stays muted
        CHECK (mutedFlags (secondNotes) == json ({false, true}));
        CHECK (secondNotes.at (1).at ("pitch") == 65);
    }
}

TEST_CASE ("T-020 AC1 clip.update changes name, color and mute state in project.get", "[commands][clips]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto clip = createClip (d, f.midi, 0, 4);
    const auto id = clip.at ("id").get<std::string>();
    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 90)}}});
    const auto notes = notesOf (d, id);

    // New clips report a color and are not muted.
    CHECK (isColorString (clip.at ("color")));
    CHECK (clip.at ("muted") == false);

    SECTION ("each property alone, then all together; notes are untouched")
    {
        auto updated = call (d, "clip.update", {{"clipId", id}, {"name", "Verse"}}).at ("clip");
        CHECK (updated.at ("name") == "Verse");
        CHECK (updated.at ("color") == clip.at ("color"));
        CHECK (updated.at ("muted") == false);
        CHECK (clipsOf (d, 0) == json::array ({updated}));

        updated = call (d, "clip.update", {{"clipId", id}, {"color", "#ff8800"}}).at ("clip");
        CHECK (updated.at ("color") == "#FF8800"); // reported in uppercase
        CHECK (updated.at ("name") == "Verse");

        updated = call (d, "clip.update", {{"clipId", id}, {"muted", true}}).at ("clip");
        CHECK (updated.at ("muted") == true);
        CHECK (updated.at ("color") == "#FF8800");

        updated = call (d, "clip.update", {{"clipId", id}, {"name", "Chorus"}, {"color", "#000000"}, {"muted", false}})
                      .at ("clip");
        CHECK (updated.at ("name") == "Chorus");
        CHECK (updated.at ("color") == "#000000");
        CHECK (updated.at ("muted") == false);
        CHECK (updated.at ("start") == 0.0);
        CHECK (updated.at ("length") == 4.0);
        CHECK (clipsOf (d, 0) == json::array ({updated}));
        CHECK (notesOf (d, id) == notes);
    }

    SECTION ("no change adds no undo step")
    {
        call (d, "clip.update", {{"clipId", id}, {"name", "Verse"}, {"color", "#102030"}, {"muted", true}});
        pumpMessageLoop();
        const auto before = projectJson (d);
        call (d, "clip.update", {{"clipId", id}});
        call (d, "clip.update", {{"clipId", id}, {"name", "Verse"}, {"color", "#102030"}, {"muted", true}});
        CHECK (projectJson (d) == before);
        CHECK (call (d, "edit.undo").at ("description") == "clip.update");
        const auto restored = clipsOf (d, 0).at (0);
        CHECK (restored.at ("name") == clip.at ("name"));
        CHECK (restored.at ("color") == clip.at ("color"));
        CHECK (restored.at ("muted") == false);
    }

    SECTION ("a color differing only in alpha is no change")
    {
        call (d, "clip.update", {{"clipId", id}, {"name", "Verse"}});
        // Not reachable through commands (they always set opaque colors), but loaded files may hold one.
        auto* model = vibe::model::findMidiClip (f.dispatcher.context().project()->edit(), id);
        REQUIRE (model != nullptr);
        model->state.setProperty (tracktion::IDs::colour,
                                  juce::VariantConverter<juce::Colour>::toVar (juce::Colour (0x80102030u)), nullptr);
        REQUIRE (model->getColour().getAlpha() == 0x80);
        pumpMessageLoop();
        const auto before = projectJson (d);
        CHECK (clipsOf (d, 0).at (0).at ("color") == "#102030");
        call (d, "clip.update", {{"clipId", id}, {"color", "#102030"}});
        CHECK (projectJson (d) == before);
        CHECK (call (d, "edit.undo").at ("description") == "clip.update");
        CHECK (clipsOf (d, 0).at (0).at ("name") == clip.at ("name"));
    }

    SECTION ("errors change nothing")
    {
        const auto before = projectJson (d);
        for (const auto* color : {"123456", "#12345", "#1234567", "#12345G", "red", "#12 456",
                                  "#\xc3\xa9\xc3\xa9\xc3\xa9" /* "#ééé": 7 bytes, not hex (and not ASCII) */})
        {
            const auto r = callExpectingError (d, "clip.update", {{"clipId", id}, {"name", "X"}, {"color", color}},
                                               ErrorCode::invalidParams);
            CHECK (r.error().data.at ("path") == "params.color");
        }
        auto r = callExpectingError (d, "clip.update", {{"clipId", id}, {"name", " "}, {"muted", true}},
                                     ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.name");
        r = callExpectingError (d, "clip.update", {{"clipId", id}, {"name", std::string (65, 'x')}},
                                ErrorCode::invalidParams);
        CHECK (r.error().data.at ("path") == "params.name");
        callExpectingError (d, "clip.update", {{"clipId", id}, {"muted", "yes"}}, ErrorCode::invalidParams);
        callExpectingError (d, "clip.update", {{"clipId", "nope"}, {"muted", true}}, ErrorCode::clipNotFound);
        CHECK (projectJson (d) == before);
    }
}

TEST_CASE ("T-020 a muted clip does not render", "[commands][clips][render]")
{
    Fixture f;
    auto& d = f.dispatcher;
    call (d, "device.addInstrument", {{"trackId", f.midi}});
    const auto id = createClip (d, f.midi, 0, 2).at ("id").get<std::string>();
    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 100)}}});
    pumpMessageLoop();

    CHECK (renderedPeak (f, "unmuted.wav", 1.0) > 0.01f);
    call (d, "clip.update", {{"clipId", id}, {"muted", true}});
    pumpMessageLoop();
    CHECK_FALSE (renderedPeak (f, "muted.wav", 1.0) > 0.0f); // exact silence
}

TEST_CASE ("T-020 AC3 each clip editing command is undoable", "[commands][clips][undo]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();
    call (d, "notes.add",
          {{"clipId", id}, {"notes", {note (60, 0, 1, 90), note (62, 1.5, 1, 90), note (64, 3, 1, 90)}}});

    SECTION ("clip.duplicate (default position)")
    {
        requireUndoable (d, "clip.duplicate", {{"clipId", id}});
    }
    SECTION ("clip.duplicate (other track)")
    {
        requireUndoable (d, "clip.duplicate", {{"clipId", id}, {"trackId", f.midi2}, {"start", 1}});
    }
    SECTION ("clip.split (with a crossing note)")
    {
        requireUndoable (d, "clip.split", {{"clipId", id}, {"beat", 2}});
    }
    SECTION ("clip.update")
    {
        requireUndoable (d, "clip.update", {{"clipId", id}, {"name", "New"}, {"color", "#334455"}, {"muted", true}});
    }
}

TEST_CASE ("T-020 clip color and mute state survive save and open", "[commands][clips][project][file]")
{
    Fixture f;
    auto& d = f.dispatcher;
    const auto id = createClip (d, f.midi, 0, 4).at ("id").get<std::string>();
    call (d, "notes.add", {{"clipId", id}, {"notes", {note (60, 0, 1, 90), note (62, 3, 1, 90)}}});
    call (d, "clip.update", {{"clipId", id}, {"color", "#0A0B0C"}, {"muted", true}});
    call (d, "clip.split", {{"clipId", id}, {"beat", 2}});
    call (d, "clip.duplicate", {{"clipId", id}, {"trackId", f.midi2}});
    pumpMessageLoop();

    const auto folder = f.testEngine.tempDir().file ("Edits.vibe");
    call (d, "project.save", {{"path", folder.getFullPathName().toStdString()}});
    const auto before = fullState (d);
    call (d, "project.new");
    call (d, "project.open", {{"path", folder.getFullPathName().toStdString()}});
    pumpMessageLoop();
    CHECK (fullState (d) == before);
}
