// T-008: project.save / project.open (project folders `<name>.vibe/`).

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ProjectFile.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandContext;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandResult;
using vibe::commands::CommandSpec;
using vibe::commands::ErrorCode;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

CommandResult callFailing (CommandDispatcher& dispatcher, std::string_view method, const json& params)
{
    auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    return result;
}

std::string projectJson (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get").dump();
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

/** Test-only undoable commands that change project state (track.create etc. arrive with T-009). */
void registerTestCommands (CommandDispatcher& dispatcher)
{
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.setTempo", true},
                                               [] (CommandContext& context, const json& params)
                                               {
                                                   context.requireProject().edit().tempoSequence.getTempo (0)->setBpm (
                                                       params.at ("bpm").get<double>());
                                                   return json::object();
                                               }));

    REQUIRE (dispatcher.registerCustomCommand (
        CommandSpec{"test.addAudioTrack", true},
        [] (CommandContext& context, const json& params)
        {
            auto& edit = context.requireProject().edit();
            auto existing = tracktion::getAudioTracks (edit);
            auto track = edit.insertNewAudioTrack (
                tracktion::TrackInsertPoint (nullptr, existing.isEmpty() ? nullptr : existing.getLast()), nullptr,
                false);
            track->setName (juce::String (params.at ("name").get<std::string>()));
            return json::object();
        }));
}

/** A project with non-default state: tempo change, 7/8 and two named tracks. */
void buildProjectWithState (CommandDispatcher& dispatcher)
{
    call (dispatcher, "project.new", {{"tempoBpm", 98.5}, {"timeSignature", {{"numerator", 7}, {"denominator", 8}}}});
    call (dispatcher, "test.addAudioTrack", {{"name", "Drums"}});
    call (dispatcher, "test.addAudioTrack", {{"name", "Bass"}});
    call (dispatcher, "test.setTempo", {{"bpm", 133.5}});
}

/** Files and folders directly inside `folder` (including hidden ones, so leftover temp files show up). */
std::vector<std::string> entriesOf (const juce::File& folder)
{
    std::vector<std::string> names;
    for (const auto& entry : folder.findChildFiles (juce::File::findFilesAndDirectories, false, "*"))
        names.push_back (entry.getFileName().toStdString());
    std::sort (names.begin(), names.end());
    return names;
}
} // namespace

TEST_CASE ("T-008 AC1 save then open yields identical project.get output", "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    const auto folder = dir.file ("My Song.vibe");

    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);
    buildProjectWithState (dispatcher);

    const auto saved = call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    CHECK (saved == json ({{"path", pathOf (folder)}}));

    const auto before = call (dispatcher, "project.get");
    REQUIRE (before.at ("tracks").size() == 2);
    CHECK (before.at ("tempoBpm") == 133.5);
    CHECK (before.at ("path") == pathOf (folder));
    CHECK (before.at ("name") == "My Song");

    SECTION ("in the same dispatcher, after replacing the project")
    {
        call (dispatcher, "project.new");
        const auto opened = call (dispatcher, "project.open", {{"path", pathOf (folder)}});
        CHECK (opened.at ("project") == before);
        CHECK (projectJson (dispatcher) == before.dump());
    }

    SECTION ("in a fresh dispatcher with no project open")
    {
        CommandDispatcher other (testEngine.engine());
        const auto opened = call (other, "project.open", {{"path", pathOf (folder)}});
        CHECK (opened.at ("project").dump() == before.dump());
        CHECK (projectJson (other) == before.dump());
    }

    SECTION ("the undo history after open is empty")
    {
        call (dispatcher, "project.open", {{"path", pathOf (folder)}});
        CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));
        CHECK (call (dispatcher, "edit.redo") == json ({{"applied", false}}));
        CHECK (projectJson (dispatcher) == before.dump());
    }

    SECTION ("save without path re-saves to the same folder; an opened project keeps its folder")
    {
        call (dispatcher, "test.setTempo", {{"bpm", 140.0}});
        CHECK (call (dispatcher, "project.save") == json ({{"path", pathOf (folder)}}));
        const auto changed = projectJson (dispatcher);

        call (dispatcher, "project.open", {{"path", pathOf (folder)}});
        CHECK (projectJson (dispatcher) == changed);

        call (dispatcher, "test.addAudioTrack", {{"name", "Keys"}});
        CHECK (call (dispatcher, "project.save") == json ({{"path", pathOf (folder)}}));
        const auto withKeys = projectJson (dispatcher);
        call (dispatcher, "project.new");
        CHECK (call (dispatcher, "project.open", {{"path", pathOf (folder)}}).at ("project").dump() == withKeys);
    }

    SECTION ("save as another folder changes path, name and audio folder only")
    {
        const auto copy = dir.file ("nested/dir/Copy.vibe"); // parents are created
        call (dispatcher, "project.save", {{"path", pathOf (copy)}});
        auto expected = before;
        expected["path"] = pathOf (copy);
        expected["name"] = "Copy";
        expected["audioFolder"] = pathOf (copy.getChildFile ("audio")); // T-210
        CHECK (call (dispatcher, "project.get") == expected);

        call (dispatcher, "project.new");
        CHECK (call (dispatcher, "project.open", {{"path", pathOf (copy)}}).at ("project") == expected);
    }
}

TEST_CASE ("T-008 AC1 project folder layout: Edit file, manifest, audio folder, no temp files", "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    const auto folder = dir.file ("layout.vibe");

    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    call (dispatcher, "project.save"); // overwrite in place

    CHECK (entriesOf (folder) == std::vector<std::string>{"audio", "project.tracktionedit", "vibe.json"});
    CHECK (folder.getChildFile ("audio").isDirectory());

    const auto edit = juce::parseXML (folder.getChildFile ("project.tracktionedit"));
    REQUIRE (edit != nullptr);
    CHECK (edit->hasTagName ("EDIT"));

    const auto manifest = json::parse (folder.getChildFile ("vibe.json").loadFileAsString().toStdString());
    CHECK (manifest.at ("format") == "vibe-project");
    CHECK (manifest.at ("formatVersion") == 1);
    CHECK (manifest.at ("appVersion") == VIBE_EXPECTED_VERSION);
}

TEST_CASE ("T-008 project.save keeps the undo history and is a mutating, non-undoable command", "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;

    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);
    CHECK (dispatcher.isMutating ("project.save"));
    CHECK (dispatcher.isMutating ("project.open"));

    call (dispatcher, "project.new");
    const auto initial = call (dispatcher, "project.get");
    call (dispatcher, "test.setTempo", {{"bpm", 150.0}});
    call (dispatcher, "project.save", {{"path", pathOf (dir.file ("undo.vibe"))}});

    const auto undo = call (dispatcher, "edit.undo");
    CHECK (undo.at ("description") == "test.setTempo");
    auto expected = initial;
    expected["path"] = pathOf (dir.file ("undo.vibe"));
    expected["name"] = "undo";
    expected["audioFolder"] = pathOf (dir.file ("undo.vibe").getChildFile ("audio")); // T-210
    expected["dirty"] = true; // T-034: undone past the saved state
    CHECK (call (dispatcher, "project.get") == expected);
}

TEST_CASE ("T-008 project.save errors: no_project, no_path, invalid paths", "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());

    CHECK (callFailing (dispatcher, "project.save", {{"path", pathOf (dir.file ("a.vibe"))}}).error().code ==
           ErrorCode::noProject);

    call (dispatcher, "project.new");
    const auto before = projectJson (dispatcher);

    const auto noPath = callFailing (dispatcher, "project.save", json::object());
    CHECK (noPath.error().code == ErrorCode::noPath);
    CHECK (noPath.toJson().at ("error").at ("code") == "no_path");

    // Absolute bad paths live in the temp dir, so a validation bug could never write elsewhere.
    for (const auto& bad : {std::string (""), std::string ("relative.vibe"), std::string ("./x.vibe"),
                            pathOf (dir.file ("without-extension")), pathOf (dir.file ("song.txt")),
                            pathOf (dir.file (".vibe")), pathOf (dir.file ("song.vibe.bak"))})
    {
        const auto result = callFailing (dispatcher, "project.save", {{"path", bad}});
        INFO (bad);
        CHECK (result.error().code == ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.path");
    }
    CHECK (entriesOf (dir.path()).empty());

    // An existing non-empty folder that is not a Vibe project is never overwritten.
    const auto foreign = dir.file ("foreign.vibe");
    REQUIRE (foreign.getChildFile ("keep.txt").create().wasOk());
    CHECK (callFailing (dispatcher, "project.save", {{"path", pathOf (foreign)}}).error().code ==
           ErrorCode::invalidParams);
    CHECK (entriesOf (foreign) == std::vector<std::string>{"keep.txt"});

    // A file at the path.
    const auto file = dir.file ("file.vibe");
    REQUIRE (file.replaceWithText ("x"));
    CHECK (callFailing (dispatcher, "project.save", {{"path", pathOf (file)}}).error().code ==
           ErrorCode::invalidParams);

    // Nothing changed, the project is still unsaved.
    CHECK (projectJson (dispatcher) == before);
    CHECK (callFailing (dispatcher, "project.save", json::object()).error().code == ErrorCode::noPath);
}

TEST_CASE ("T-008 AC2 opening a missing or corrupt project returns a structured error, engine keeps running",
           "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;

    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);

    // A valid saved project to corrupt in different ways.
    const auto good = dir.file ("good.vibe");
    buildProjectWithState (dispatcher);
    call (dispatcher, "project.save", {{"path", pathOf (good)}});

    // The currently open project (must survive every failed open).
    call (dispatcher, "project.new", {{"tempoBpm", 77.0}});
    call (dispatcher, "test.addAudioTrack", {{"name", "Current"}});
    const auto current = projectJson (dispatcher);

    const auto copyOfGood = [&] (const juce::String& name)
    {
        const auto target = dir.file (name);
        REQUIRE (good.copyDirectoryTo (target));
        return target;
    };

    struct Case
    {
        std::string label;
        juce::File folder;
        ErrorCode expected;
    };

    std::vector<Case> cases;
    cases.push_back ({"missing folder", dir.file ("missing.vibe"), ErrorCode::notFound});

    {
        auto f = copyOfGood ("garbage-xml.vibe");
        REQUIRE (f.getChildFile ("project.tracktionedit").replaceWithText ("<EDIT><<< this is not xml"));
        cases.push_back ({"garbage Edit XML", f, ErrorCode::invalidProject});
    }
    {
        auto f = copyOfGood ("binary.vibe");
        const char bytes[] = {'\x00', '\x01', '\xff', '\xfe', 'x'};
        REQUIRE (f.getChildFile ("project.tracktionedit").replaceWithData (bytes, sizeof (bytes)));
        cases.push_back ({"binary Edit file", f, ErrorCode::invalidProject});
    }
    {
        auto f = copyOfGood ("wrong-root.vibe");
        REQUIRE (f.getChildFile ("project.tracktionedit").replaceWithText ("<NOTANEDIT/>"));
        cases.push_back ({"XML without EDIT root", f, ErrorCode::invalidProject});
    }
    {
        auto f = copyOfGood ("no-edit.vibe");
        REQUIRE (f.getChildFile ("project.tracktionedit").deleteFile());
        cases.push_back ({"missing Edit file", f, ErrorCode::invalidProject});
    }
    {
        auto f = copyOfGood ("no-manifest.vibe");
        REQUIRE (f.getChildFile ("vibe.json").deleteFile());
        cases.push_back ({"missing manifest", f, ErrorCode::invalidProject});
    }
    {
        auto f = copyOfGood ("bad-manifest.vibe");
        REQUIRE (f.getChildFile ("vibe.json").replaceWithText ("{not json"));
        cases.push_back ({"corrupt manifest", f, ErrorCode::invalidProject});
    }
    {
        auto f = copyOfGood ("newer.vibe");
        REQUIRE (f.getChildFile ("vibe.json").replaceWithText (R"({"format":"vibe-project","formatVersion":999})"));
        cases.push_back ({"newer format version", f, ErrorCode::invalidProject});
    }
    {
        auto f = dir.file ("plain-file.vibe");
        REQUIRE (f.replaceWithText ("not a folder"));
        cases.push_back ({"file instead of folder", f, ErrorCode::invalidProject});
    }
    {
        auto f = dir.file ("empty.vibe");
        REQUIRE (f.createDirectory().wasOk());
        cases.push_back ({"empty folder", f, ErrorCode::invalidProject});
    }

    for (const auto& c : cases)
    {
        INFO (c.label);
        const auto result = callFailing (dispatcher, "project.open", {{"path", pathOf (c.folder)}});
        CHECK (result.error().code == c.expected);
        CHECK_FALSE (result.error().message.empty());
        CHECK (result.error().data.at ("path").get<std::string>().rfind (pathOf (c.folder), 0) == 0);

        // The engine keeps running and the previously open project is still open, undo history intact.
        CHECK (projectJson (dispatcher) == current);
    }

    SECTION ("invalid paths: wrong extension, relative, empty")
    {
        const auto wrongExtension = copyOfGood ("song.notvibe");
        for (const auto& bad : {pathOf (wrongExtension), std::string ("good.vibe"), std::string ("")})
        {
            INFO (bad);
            const auto result = callFailing (dispatcher, "project.open", {{"path", bad}});
            CHECK (result.error().code == ErrorCode::invalidParams);
            CHECK (result.error().data.at ("path") == "params.path");
        }
        CHECK (callFailing (dispatcher, "project.open", json::object()).error().code == ErrorCode::invalidParams);
        CHECK (projectJson (dispatcher) == current);
    }

    // Undo still applies to the project that stayed open.
    CHECK (call (dispatcher, "edit.undo").at ("description") == "test.addAudioTrack");

    // And a valid project still opens afterwards.
    CHECK (call (dispatcher, "project.open", {{"path", pathOf (good)}}).at ("project").at ("tempoBpm") == 133.5);
}

TEST_CASE ("T-008 AC2 a failed open with no project open leaves no project open", "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());

    const auto result = callFailing (dispatcher, "project.open", {{"path", pathOf (dir.file ("nope.vibe"))}});
    CHECK (result.error().code == ErrorCode::notFound);
    CHECK (result.toJson().at ("error").at ("code") == "not_found");
    CHECK (dispatcher.dispatch ("project.get").error().code == ErrorCode::noProject);
    call (dispatcher, "project.new"); // still answering
}

namespace
{
/** Rewrites the saved Edit XML of `folder` with `change` applied to its TEMPOSEQUENCE element. */
template <typename Change>
void editTempoSequence (const juce::File& folder, Change&& change)
{
    const auto editFile = folder.getChildFile ("project.tracktionedit");
    auto xml = juce::parseXML (editFile);
    REQUIRE (xml != nullptr);
    auto* sequence = xml->getChildByName ("TEMPOSEQUENCE");
    REQUIRE (sequence != nullptr);
    REQUIRE (sequence->getChildByName ("TEMPO") != nullptr);
    REQUIRE (sequence->getChildByName ("TIMESIG") != nullptr);
    change (*sequence);
    REQUIRE (xml->writeTo (editFile));
}
} // namespace

TEST_CASE ("T-008 AC2 an Edit with out-of-range tempo or time signature fails to open with invalid_project",
           "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);

    const auto good = dir.file ("good.vibe");
    buildProjectWithState (dispatcher);
    call (dispatcher, "project.save", {{"path", pathOf (good)}});

    call (dispatcher, "project.new", {{"tempoBpm", 77.0}});
    const auto current = projectJson (dispatcher);

    struct Case
    {
        std::string label;
        std::function<void (juce::XmlElement&)> change;
        std::string reasonMentions;
    };

    const std::vector<Case> cases{
        {"tempo -1", [] (juce::XmlElement& s) { s.getChildByName ("TEMPO")->setAttribute ("bpm", -1.0); }, "tempoBpm"},
        {"tempo 0", [] (juce::XmlElement& s) { s.getChildByName ("TEMPO")->setAttribute ("bpm", 0.0); }, "tempoBpm"},
        {"tempo 5000", [] (juce::XmlElement& s) { s.getChildByName ("TEMPO")->setAttribute ("bpm", 5000.0); },
         "tempoBpm"},
        {"time signature 0/0",
         [] (juce::XmlElement& s)
         {
             auto* sig = s.getChildByName ("TIMESIG");
             sig->setAttribute ("numerator", 0);
             sig->setAttribute ("denominator", 0);
         },
         "timeSignature"},
        {"time signature 4/0", [] (juce::XmlElement& s)
         { s.getChildByName ("TIMESIG")->setAttribute ("denominator", 0); }, "timeSignature.denominator"},
        {"time signature 33/4", [] (juce::XmlElement& s)
         { s.getChildByName ("TIMESIG")->setAttribute ("numerator", 33); }, "timeSignature.numerator"},
        {"second tempo change -1",
         [] (juce::XmlElement& s)
         {
             auto second = std::make_unique<juce::XmlElement> (*s.getChildByName ("TEMPO"));
             second->setAttribute ("startBeat", 8.0);
             second->setAttribute ("bpm", -1.0);
             s.addChildElement (second.release()); // `s` takes ownership
         },
         "tempo change 1"},
        {"second time signature 0/0",
         [] (juce::XmlElement& s)
         {
             auto second = std::make_unique<juce::XmlElement> (*s.getChildByName ("TIMESIG"));
             second->setAttribute ("startBeat", 8.0);
             second->setAttribute ("numerator", 0);
             second->setAttribute ("denominator", 0);
             s.addChildElement (second.release()); // `s` takes ownership
         },
         "time signature change 1"},
    };

    int index = 0;
    for (const auto& c : cases)
    {
        INFO (c.label);
        const auto folder = dir.file ("bad-" + juce::String (index++) + ".vibe");
        REQUIRE (good.copyDirectoryTo (folder));
        editTempoSequence (folder, c.change);

        const auto result = callFailing (dispatcher, "project.open", {{"path", pathOf (folder)}});
        CHECK (result.error().code == ErrorCode::invalidProject);
        CHECK (result.toJson().at ("error").at ("code") == "invalid_project");
        CHECK (result.error().data.at ("path") == pathOf (folder.getChildFile ("project.tracktionedit")));
        CHECK (result.error().message.find (c.reasonMentions) != std::string::npos);
        CHECK (projectJson (dispatcher) == current); // previous project stays open
    }

    // In-range values still open (the check is not over-strict).
    const auto edge = dir.file ("edge.vibe");
    REQUIRE (good.copyDirectoryTo (edge));
    editTempoSequence (edge,
                       [] (juce::XmlElement& s)
                       {
                           s.getChildByName ("TEMPO")->setAttribute ("bpm", 999.0);
                           s.getChildByName ("TIMESIG")->setAttribute ("numerator", 32);
                           s.getChildByName ("TIMESIG")->setAttribute ("denominator", 1);
                       });
    const auto opened = call (dispatcher, "project.open", {{"path", pathOf (edge)}}).at ("project");
    CHECK (opened.at ("tempoBpm") == 999.0);
    CHECK (opened.at ("timeSignature") == json ({{"numerator", 32}, {"denominator", 1}}));
}

TEST_CASE ("T-008 path validator: absolute paths only, no ~, no drive- or root-relative Windows paths",
           "[project][file]")
{
    using vibe::model::absolutePathProblem;
    using vibe::model::PathRules;

    SECTION ("POSIX rules")
    {
        for (const auto* ok : {"/a.vibe", "/home/me/Songs/demo.vibe", "//net/x.vibe"})
        {
            INFO (ok);
            CHECK_FALSE (absolutePathProblem (ok, PathRules::posix).has_value());
        }
        for (const auto* bad : {"", "a.vibe", "./a.vibe", "../a.vibe", "~/a.vibe", "~", "~user/a.vibe", "C:\\a.vibe",
                                "C:x.vibe", "\\a.vibe"})
        {
            INFO (bad);
            CHECK (absolutePathProblem (bad, PathRules::posix).has_value());
        }
    }

    SECTION ("Windows rules")
    {
        for (const auto* ok : {"C:\\Songs\\a.vibe", "c:/Songs/a.vibe", "Z:\\a.vibe", "\\\\server\\share\\a.vibe",
                               "//server/share/a.vibe", "\\\\?\\C:\\a.vibe"})
        {
            INFO (ok);
            CHECK_FALSE (absolutePathProblem (ok, PathRules::windows).has_value());
        }
        for (const auto* bad : {"", "a.vibe", ".\\a.vibe", "C:x.vibe", "C:", "C:a\\b.vibe", "\\x.vibe", "/x.vibe",
                                "\\\\\\x.vibe", "~\\a.vibe", "~/a.vibe", "1:\\a.vibe"})
        {
            INFO (bad);
            CHECK (absolutePathProblem (bad, PathRules::windows).has_value());
        }
    }

    SECTION ("native rules are used by project.save and project.open (rejected before any file system access)")
    {
        vibe::test::TestEngine testEngine;
        CommandDispatcher dispatcher (testEngine.engine());
        call (dispatcher, "project.new");

        // A unique name so that the (never expected) expansion of ~ could be detected without touching anything.
        const auto unique = "vibe-t008-never-created-" + juce::Uuid().toString().toStdString() + ".vibe";
        const auto home = juce::File::getSpecialLocation (juce::File::userHomeDirectory);
        for (const auto& bad : {"~/" + unique, "~" + unique, "C:" + unique, "\\" + unique})
        {
            INFO (bad);
            for (const auto* method : {"project.save", "project.open"})
            {
                const auto result = callFailing (dispatcher, method, {{"path", bad}});
                CHECK (result.error().code == ErrorCode::invalidParams);
                CHECK (result.error().data.at ("path") == "params.path");
            }
        }
        CHECK_FALSE (home.getChildFile (juce::String (unique)).exists());
    }
}

TEST_CASE ("T-008 save into an existing folder: hidden entries, interrupted first save, save as over a project",
           "[project][file]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    registerTestCommands (dispatcher);
    call (dispatcher, "project.new", {{"tempoBpm", 101.0}});

    SECTION ("a folder holding only hidden entries is not empty and is refused")
    {
        const auto withGit = dir.file ("git.vibe");
        REQUIRE (withGit.getChildFile (".git").createDirectory().wasOk());
        const auto withDotFile = dir.file ("dotfile.vibe");
        REQUIRE (withDotFile.createDirectory().wasOk());
        REQUIRE (withDotFile.getChildFile (".hidden").replaceWithText ("keep"));

        for (const auto& folder : {withGit, withDotFile})
        {
            INFO (pathOf (folder));
            const auto before = entriesOf (folder);
            CHECK (callFailing (dispatcher, "project.save", {{"path", pathOf (folder)}}).error().code ==
                   ErrorCode::invalidParams);
            CHECK (entriesOf (folder) == before);
        }
        CHECK (withDotFile.getChildFile (".hidden").loadFileAsString() == "keep");
    }

    SECTION ("an empty existing folder is used")
    {
        const auto empty = dir.file ("empty.vibe");
        REQUIRE (empty.createDirectory().wasOk());
        call (dispatcher, "project.save", {{"path", pathOf (empty)}});
        CHECK (entriesOf (empty) == std::vector<std::string>{"audio", "project.tracktionedit", "vibe.json"});
    }

    SECTION ("an interrupted first save is recoverable: saving to the same path again succeeds")
    {
        // Reference save to learn the real manifest; then simulate the states a crash can leave behind.
        const auto reference = dir.file ("reference.vibe");
        call (dispatcher, "project.save", {{"path", pathOf (reference)}});
        call (dispatcher, "project.new", {{"tempoBpm", 123.0}}); // unsaved project, as in a first save
        const auto expectedTempo = 123.0;

        const auto manifest = reference.getChildFile ("vibe.json");
        const auto editFile = reference.getChildFile ("project.tracktionedit");

        struct Leftover
        {
            std::string label;
            std::function<void (const juce::File&)> create;
        };
        const std::vector<Leftover> leftovers{
            {"audio folder only",
             [] (const juce::File& f) { REQUIRE (f.getChildFile ("audio").createDirectory().wasOk()); }},
            {"manifest only (crash before the Edit file)",
             [&] (const juce::File& f)
             {
                 REQUIRE (f.createDirectory().wasOk());
                 REQUIRE (manifest.copyFileTo (f.getChildFile ("vibe.json")));
                 REQUIRE (f.getChildFile ("audio").createDirectory().wasOk());
             }},
            {"manifest and a partial Edit temp file",
             [&] (const juce::File& f)
             {
                 REQUIRE (f.createDirectory().wasOk());
                 REQUIRE (manifest.copyFileTo (f.getChildFile ("vibe.json")));
                 REQUIRE (f.getChildFile (".project_temp1a2b3c4d.tracktionedit").replaceWithText ("<EDIT"));
             }},
            {"manifest temp file only",
             [] (const juce::File& f)
             {
                 REQUIRE (f.createDirectory().wasOk());
                 REQUIRE (f.getChildFile (".vibe_temp00ff.json").replaceWithText ("{"));
             }},
            {"Edit file only (no manifest)",
             [&] (const juce::File& f)
             {
                 REQUIRE (f.createDirectory().wasOk());
                 REQUIRE (editFile.copyFileTo (f.getChildFile ("project.tracktionedit")));
             }},
        };

        int index = 0;
        for (const auto& leftover : leftovers)
        {
            INFO (leftover.label);
            const auto folder = dir.file ("interrupted-" + juce::String (index++) + ".vibe");
            leftover.create (folder);

            // Opening the incomplete folder fails cleanly ...
            CHECK (callFailing (dispatcher, "project.open", {{"path", pathOf (folder)}}).error().code ==
                   ErrorCode::invalidProject);
            // ... and saving to it again completes the save.
            call (dispatcher, "project.save", {{"path", pathOf (folder)}});
            const auto saved = projectJson (dispatcher);

            CommandDispatcher other (testEngine.engine());
            const auto opened = call (other, "project.open", {{"path", pathOf (folder)}}).at ("project");
            CHECK (opened.dump() == saved);
            CHECK (opened.at ("tempoBpm") == expectedTempo);

            call (dispatcher, "project.new", {{"tempoBpm", expectedTempo}}); // next case starts unsaved again
        }
    }

    SECTION ("save as over a different Vibe project is refused; the other project is untouched")
    {
        const auto other = dir.file ("other.vibe");
        call (dispatcher, "project.save", {{"path", pathOf (other)}});
        REQUIRE (other.getChildFile ("audio").getChildFile ("take.wav").replaceWithText ("audio data"));
        const auto otherEdit = other.getChildFile ("project.tracktionedit").loadFileAsString();
        const auto otherEntries = entriesOf (other);

        // A new, unsaved project.
        call (dispatcher, "project.new", {{"tempoBpm", 140.0}});
        auto result = callFailing (dispatcher, "project.save", {{"path", pathOf (other)}});
        CHECK (result.error().code == ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.path");
        CHECK (result.error().message.find ("another Vibe project") != std::string::npos);

        // A project saved elsewhere, saved as over `other`.
        const auto mine = dir.file ("mine.vibe");
        call (dispatcher, "project.save", {{"path", pathOf (mine)}});
        result = callFailing (dispatcher, "project.save", {{"path", pathOf (other)}});
        CHECK (result.error().code == ErrorCode::invalidParams);
        CHECK (call (dispatcher, "project.get").at ("path") == pathOf (mine)); // folder unchanged

        CHECK (other.getChildFile ("project.tracktionedit").loadFileAsString() == otherEdit);
        CHECK (entriesOf (other) == otherEntries);
        CHECK (other.getChildFile ("audio").getChildFile ("take.wav").loadFileAsString() == "audio data");

        // A project with a newer format is never overwritten either.
        const auto newer = dir.file ("newer.vibe");
        REQUIRE (other.copyDirectoryTo (newer));
        REQUIRE (newer.getChildFile ("vibe.json").replaceWithText (R"({"format":"vibe-project","formatVersion":999})"));
        CHECK (callFailing (dispatcher, "project.save", {{"path", pathOf (newer)}}).error().code ==
               ErrorCode::invalidParams);

        // Saving to the project's own folder (explicit path, even with extra user files in it) still works.
        REQUIRE (mine.getChildFile ("notes.txt").replaceWithText ("mine"));
        CHECK (call (dispatcher, "project.save", {{"path", pathOf (mine)}}) == json ({{"path", pathOf (mine)}}));

        // And after opening `other`, saving to it is a plain re-save.
        call (dispatcher, "project.open", {{"path", pathOf (other)}});
        CHECK (call (dispatcher, "project.save", {{"path", pathOf (other)}}) == json ({{"path", pathOf (other)}}));
    }
}

// T-009 rebase: a saved Edit whose tracks are out of order (a track before the Edit's non-track state) is
// sorted while loading and must not leave a stray undo step for the message loop to record later (the
// dispatcher's debug tripwire would abort the test binary on the next command). project.open also calls
// settlePendingChanges() before clearing the undo history; with the current Tracktion version the load
// itself already sorts, so this is a regression guard for both.
TEST_CASE ("T-009 opening a project with out-of-order tracks creates no undo step", "[project][file][tracks]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    const auto folder = dir.file ("Unsorted.vibe");
    using vibe::test::pumpMessageLoop;

    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Drums"}});
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Keys"}});
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    const auto saved = call (dispatcher, "project.get");

    // Move the first track element to the front of EDIT in the saved file (the tracks keep their relative
    // order, so the stable sort by type restores the saved arrangement).
    const auto editFile = folder.getChildFile ("project.tracktionedit");
    auto xml = juce::parseXML (editFile);
    REQUIRE (xml != nullptr);
    auto* const firstTrack = xml->getChildByName (tracktion::IDs::TRACK.toString());
    REQUIRE (firstTrack != nullptr);
    REQUIRE (xml->getFirstChildElement() != firstTrack);
    xml->removeChildElement (firstTrack, false);
    xml->prependChildElement (firstTrack);
    REQUIRE (xml->writeTo (editFile));

    call (dispatcher, "project.new");
    pumpMessageLoop();
    call (dispatcher, "project.open", {{"path", pathOf (folder)}});
    CHECK (dispatcher.context().project()->undoManager().getUndoDescriptions().isEmpty());

    // Settled while loading: the moved track is back after the Edit's non-track state.
    const auto& state = dispatcher.context().project()->edit().state;
    CHECK_FALSE (state.getChild (0).hasType (tracktion::IDs::TRACK));
    CHECK (state.getChild (state.getNumChildren() - 1).hasType (tracktion::IDs::TRACK));

    pumpMessageLoop (500);
    CHECK (dispatcher.context().project()->undoManager().getUndoDescriptions().isEmpty());
    CHECK (call (dispatcher, "edit.undo").at ("applied") == false);

    CHECK (call (dispatcher, "project.get").at ("tracks") == saved.at ("tracks"));
}
