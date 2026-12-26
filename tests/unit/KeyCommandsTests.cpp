// T-129: the key of the song: key.set, key.move, key.remove and keyChanges in project.get.
// AC1: key changes are added, changed, moved and removed, each as one undo step, and survive save and open.
// AC3: changing the key leaves all notes unchanged.
// Also: no key, spelling, errors, limits, batches, versions.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/KeyChanges.h"
#include "vibe/model/Project.h"

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;

namespace
{
struct Fixture
{
    Fixture() { run ("project.new"); }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    /** The error of a call that must fail and leave the project as it is. */
    vibe::commands::CommandError fail (std::string_view method, const json& params)
    {
        const auto before = run ("project.get");
        const auto steps = undoSteps();
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (run ("project.get") == before);
        CHECK (undoSteps() == steps);
        return result.error();
    }

    std::string setKey (const std::string& root, const std::string& scale, double start = 0.0)
    {
        return run ("key.set", {{"root", root}, {"scale", scale}, {"start", start}}).at ("keyChange").at ("id");
    }

    json keyChanges() { return run ("project.get").at ("keyChanges"); }

    /** The key changes as "0 F# minor". */
    std::vector<std::string> keys()
    {
        std::vector<std::string> list;
        for (const auto& change : keyChanges())
            list.push_back (change.at ("start").dump() + " " + change.at ("name").get<std::string>());
        return list;
    }

    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }

    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
};

using Keys = std::vector<std::string>;
} // namespace

TEST_CASE ("T-129 AC1 key changes are added, changed, moved and removed, each as one undo step", "[key]")
{
    Fixture f;
    CHECK (f.keyChanges() == json::array()); // no key, not C major

    std::vector<Keys> states{f.keys()};
    std::vector<std::string> methods;
    const auto step = [&] (const std::string& method, const json& params, const Keys& expected)
    {
        const auto result = f.run (method, params);
        INFO (method << " " << params.dump());
        CHECK (f.keys() == expected);
        CHECK (f.undoSteps() == static_cast<int> (states.size()));
        CHECK (f.run ("project.get").at ("dirty") == true);
        states.push_back (expected);
        methods.push_back (method);
        return result;
    };

    const auto first = step ("key.set", {{"root", "A"}, {"scale", "minor"}}, {"0.0 A minor"}).at ("keyChange");
    CHECK (first == json{{"id", first.at ("id")},
                         {"start", 0.0},
                         {"root", "A"},
                         {"scale", "minor"},
                         {"name", "A minor"},
                         {"notes", {"A", "B", "C", "D", "E", "F", "G"}}});
    step ("key.set", {{"root", "C"}, {"scale", "major"}, {"start", 64}}, {"0.0 A minor", "64.0 C major"});
    // Added between the two.
    const auto middle = step ("key.set", {{"root", "D"}, {"scale", "dorian"}, {"start", 32.5}},
                              {"0.0 A minor", "32.5 D dorian", "64.0 C major"})
                            .at ("keyChange")
                            .at ("id");
    // Changed: the same id.
    const auto changed = step ("key.set", {{"root", "F#"}, {"scale", "harmonicMinor"}, {"start", 32.5}},
                               {"0.0 A minor", "32.5 F# harmonic minor", "64.0 C major"});
    CHECK (changed.at ("keyChange").at ("id") == middle);
    // Moved past another one.
    const auto moved = step ("key.move", {{"keyChangeId", middle}, {"start", 96}},
                             {"0.0 A minor", "64.0 C major", "96.0 F# harmonic minor"});
    CHECK (moved.at ("keyChange") == f.keyChanges().at (2));
    CHECK (moved.at ("keyChange").at ("id") == middle);
    const auto left =
        step ("key.remove", {{"keyChangeId", first.at ("id")}}, {"64.0 C major", "96.0 F# harmonic minor"});
    CHECK (left.at ("keyChanges") == f.keyChanges());

    for (auto i = states.size() - 1; i > 0; --i)
    {
        CHECK (f.run ("edit.undo").at ("description") == methods[i - 1]);
        CHECK (f.keys() == states[i - 1]);
    }
    CHECK (f.undoSteps() == 0);
    for (std::size_t i = 1; i < states.size(); ++i)
    {
        f.run ("edit.redo");
        CHECK (f.keys() == states[i]);
    }
}

TEST_CASE ("T-129 AC1 key changes survive save and open", "[key][project]")
{
    Fixture f;
    const auto folder = f.testEngine.tempDir().file ("Keys.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.open", {{"path", folder}});
    CHECK (f.keyChanges() == json::array()); // still no key

    f.run ("track.create", {{"kind", "midi"}});
    double start = 0.0;
    for (const auto scale : vibe::theory::allScales())
        f.setKey ("Bb", std::string (vibe::schema::toString (scale)), std::exchange (start, start + 10.0 / 3.0));
    f.setKey ("C#", "minor", 100);
    const auto saved = f.keyChanges();
    CHECK (saved.size() == vibe::theory::allScales().size() + 1);
    f.run ("project.save");
    CHECK (f.run ("project.get").at ("dirty") == false);
    f.run ("project.new");
    CHECK (f.keyChanges() == json::array());
    f.run ("project.open", {{"path", folder}});
    CHECK (f.keyChanges() == saved);

    // Ids given out after opening are new.
    const auto added = f.setKey ("E", "major", 200);
    for (const auto& change : saved)
        CHECK (change.at ("id") != added);
}

TEST_CASE ("T-129 AC3 changing the key leaves all notes unchanged", "[key]")
{
    Fixture f;
    const auto track = f.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
    const auto clip =
        f.run ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 8}}).at ("clip").at ("id");
    auto notes = json::array();
    for (int i = 0; i < 12; ++i)
        notes.push_back ({{"pitch", 60 + i}, {"start", i * 0.5}, {"length", 0.4}, {"velocity", 40 + i}});
    f.run ("notes.add", {{"clipId", clip}, {"notes", notes}});
    // A looped clip, too.
    const auto looped = f.run ("clip.duplicate", {{"clipId", clip}, {"start", 16}}).at ("clip").at ("id");
    f.run ("clip.setLoop", {{"clipId", looped}, {"enabled", true}, {"loopLength", 3}});
    f.run ("clip.resize", {{"clipId", looped}, {"length", 12}});

    const auto content = [&]
    {
        return json{{"tracks", f.run ("project.get").at ("tracks")},
                    {"notes", f.run ("notes.list", {{"clipId", clip}})},
                    {"looped", f.run ("notes.list", {{"clipId", looped}})}};
    };
    const auto before = content();
    REQUIRE (before.at ("notes").at ("notes").size() == 12);

    f.setKey ("C", "major");
    CHECK (content() == before);
    f.setKey ("F#", "minorPentatonic");
    CHECK (content() == before);
    const auto inside = f.setKey ("Eb", "blues", 2);
    CHECK (content() == before);
    f.run ("key.move", {{"keyChangeId", inside}, {"start", 18}});
    CHECK (content() == before);
    f.run ("key.remove", {{"keyChangeId", inside}});
    CHECK (content() == before);
    f.run ("edit.undo");
    f.run ("edit.undo");
    CHECK (content() == before);
}

TEST_CASE ("T-129 a key is stored under its usual name, and the same key again changes nothing", "[key]")
{
    Fixture f;
    const auto id = f.setKey ("A#", "major");
    const auto change = f.keyChanges().at (0);
    CHECK (change.at ("root") == "Bb");
    CHECK (change.at ("name") == "Bb major");
    CHECK (change.at ("notes") == json{"Bb", "C", "D", "Eb", "F", "G", "A"});

    CHECK (f.setKey ("Bb", "major") == id);
    CHECK (f.setKey ("A#", "major") == id);
    f.run ("key.move", {{"keyChangeId", id}, {"start", 0}});
    CHECK (f.undoSteps() == 1);

    // The other name of the same key is a change where both are usual.
    f.setKey ("F#", "major");
    f.setKey ("Gb", "major");
    CHECK (f.keys() == Keys{"0.0 Gb major"});
    CHECK (f.undoSteps() == 3);
}

TEST_CASE ("T-129 wrong key changes are refused and change nothing", "[key]")
{
    Fixture f;
    const auto first = f.setKey ("C", "major");
    const auto second = f.setKey ("G", "major", 16);
    const auto check = [&] (std::string_view method, const json& params, const std::string& path)
    {
        const auto error = f.fail (method, params);
        CHECK (error.code == ErrorCode::invalidParams);
        CHECK (error.data.at ("path") == path);
    };
    check ("key.move", {{"keyChangeId", second}, {"start", 0}}, "params.start");
    check ("key.move", {{"keyChangeId", second}, {"start", 1e9}}, "params.start");
    check ("key.move", {{"keyChangeId", second}, {"start", std::numeric_limits<double>::quiet_NaN()}}, "params.start");
    check ("key.move", {{"keyChangeId", "no such id"}, {"start", 4}}, "params.keyChangeId");
    check ("key.remove", {{"keyChangeId", ""}}, "params.keyChangeId");
    check ("key.set", {{"root", "C"}, {"scale", "major"}, {"start", 1e9}}, "params.start");
    CHECK (f.fail ("key.set", {{"root", "C"}, {"scale", "major"}, {"start", -1}}).code == ErrorCode::invalidParams);
    CHECK (f.fail ("key.set", {{"root", "H"}, {"scale", "major"}}).code == ErrorCode::invalidParams);
    CHECK (f.fail ("key.set", {{"root", "C"}, {"scale", "happy"}}).code == ErrorCode::invalidParams);
    CHECK (f.fail ("key.set", {{"root", "C"}}).code == ErrorCode::invalidParams);
    f.run ("key.remove", {{"keyChangeId", first}});
    check ("key.remove", {{"keyChangeId", first}}, "params.keyChangeId"); // already removed
}

TEST_CASE ("T-129 a project holds a limited number of key changes", "[key]")
{
    Fixture f;
    for (int start = 0; start < vibe::model::maxKeyChanges;)
    {
        auto commands = json::array(); // a batch takes 256 commands
        for (int i = 0; i < 200; ++i)
            commands.push_back (
                {{"method", "key.set"}, {"params", {{"root", "C"}, {"scale", "major"}, {"start", start++}}}});
        f.run ("edit.batch", {{"commands", commands}});
    }
    REQUIRE (f.keyChanges().size() == static_cast<std::size_t> (vibe::model::maxKeyChanges));
    const auto error = f.fail ("key.set", {{"root", "D"}, {"scale", "major"}, {"start", 5000}});
    CHECK (error.code == ErrorCode::limitExceeded);
    CHECK (error.data == json{{"what", "keyChanges"}, {"limit", vibe::model::maxKeyChanges}});
    f.setKey ("D", "major", 7); // an existing one can still change
}

TEST_CASE ("T-129 key commands work in a batch, with references", "[key][batch]")
{
    Fixture f;
    const auto set = [] (const char* root, double start)
    { return json{{"method", "key.set"}, {"params", {{"root", root}, {"scale", "minor"}, {"start", start}}}}; };
    f.run ("edit.batch",
           {{"commands",
             {set ("A", 0),
              set ("B", 8),
              {{"method", "key.move"},
               {"params", {{"keyChangeId", {{"$result", 1}, {"path", "keyChange.id"}}}, {"start", 12}}}}}}});
    CHECK (f.keys() == Keys{"0.0 A minor", "12.0 B minor"});
    CHECK (f.undoSteps() == 1);
}

TEST_CASE ("T-129 an entry that this version does not know is left out and kept in the file", "[key][project]")
{
    Fixture f;
    f.setKey ("A", "minor");
    f.setKey ("C", "major", 8);
    auto list = f.dispatcher.context().project()->edit().state.getChildWithName ("VIBEKEYCHANGES");
    REQUIRE (list.getNumChildren() == 2);
    list.getChild (1).setProperty ("scale", "enigmatic", nullptr);
    CHECK (f.keys() == Keys{"0.0 A minor"});

    const auto folder = f.testEngine.tempDir().file ("Newer.vibe").getFullPathName().toStdString();
    f.run ("project.save", {{"path", folder}});
    f.run ("project.open", {{"path", folder}});
    CHECK (f.keys() == Keys{"0.0 A minor"});
    CHECK (f.dispatcher.context().project()->edit().state.getChildWithName ("VIBEKEYCHANGES").getNumChildren() == 2);
}

TEST_CASE ("T-129 versions keep the key and version.diff lists its changes", "[key][versions]")
{
    Fixture f;
    const auto first = f.setKey ("A", "minor");
    const auto second = f.setKey ("C", "major", 16);
    const auto third = f.setKey ("G", "major", 32);
    f.run ("project.save", {{"path", f.testEngine.tempDir().file ("V.vibe").getFullPathName().toStdString()}});
    const auto version = f.run ("version.save", {{"name", "one"}}).at ("version").at ("id");
    const auto saved = f.keyChanges();

    f.setKey ("A", "harmonicMinor");
    f.run ("key.move", {{"keyChangeId", second}, {"start", 24}});
    f.run ("key.remove", {{"keyChangeId", third}});
    f.setKey ("D", "dorian", 48);
    const auto diff = f.run ("version.diff", {{"from", version}, {"to", "current"}});
    std::vector<std::string> lines;
    for (const auto& change : diff.at ("changes"))
        lines.push_back (change.at ("kind").get<std::string>() + ": " + change.at ("description").get<std::string>());
    CHECK (lines == std::vector<std::string>{
                        "keyRemoved: Key G major at beat 32 removed",
                        "keyChanged: Key at beat 0 changed from A minor to A harmonic minor",
                        "keyChanged: Key C major moved from beat 16 to beat 24",
                        "keyAdded: Key D dorian added at beat 48",
                    });
    CHECK (diff.at ("summary") == "1 key added, 1 key removed, 2 key changes.");

    f.run ("version.save", {{"name", "two"}});
    f.run ("version.switch", {{"id", version}});
    CHECK (f.keyChanges() == saved);
}
