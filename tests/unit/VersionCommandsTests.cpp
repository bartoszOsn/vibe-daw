// T-079: project versions (version.save, version.list, version.switch).

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::AccessLevel;
using vibe::commands::CommandDispatcher;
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

ErrorCode failingCode (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    return result.error().code;
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

json project (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "project.get");
}

/** project.get without the fields that describe the file rather than the state (dirty). */
json state (CommandDispatcher& dispatcher)
{
    auto snapshot = project (dispatcher);
    snapshot.erase ("dirty");
    return snapshot;
}

json versions (CommandDispatcher& dispatcher)
{
    return call (dispatcher, "version.list");
}

std::int64_t folderSize (const juce::File& folder)
{
    std::int64_t total = 0;
    for (const auto& file : folder.findChildFiles (juce::File::findFiles, true, "*"))
        total += file.getSize();
    return total;
}

/** A saved project with one MIDI track; returns its folder. */
juce::File savedProject (CommandDispatcher& dispatcher, const vibe::test::TempDir& dir,
                         const juce::String& name = "Song.vibe")
{
    const auto folder = dir.file (name);
    call (dispatcher, "project.new");
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    return folder;
}
} // namespace

TEST_CASE ("T-079 AC1 save v1, change tempo, save v2, switch to v1: project.get equals the v1 state", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto folder = savedProject (dispatcher, dir);

    const auto v1 = call (dispatcher, "version.save", {{"name", "v1 at 120"}}).at ("version");
    const auto v1State = project (dispatcher);
    CHECK (v1.at ("id") == "v1");
    CHECK (v1.at ("name") == "v1 at 120");
    CHECK (v1.at ("auto") == false);
    CHECK_FALSE (v1.contains ("parent"));

    call (dispatcher, "transport.setTempo", {{"tempoBpm", 90.0}});
    call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Vox"}});
    const auto v2 = call (dispatcher, "version.save", {{"name", "slower"}, {"note", "90 bpm, vocals"}}).at ("version");
    const auto v2State = state (dispatcher);
    CHECK (v2.at ("id") == "v2");
    CHECK (v2.at ("parent") == "v1");
    CHECK (v2.at ("note") == "90 bpm, vocals");

    const auto switched = call (dispatcher, "version.switch", {{"id", "v1"}});
    CHECK_FALSE (switched.contains ("autoVersion")); // v2 holds every change
    CHECK (switched.at ("project") == v1State);
    CHECK (project (dispatcher) == v1State); // incl. dirty: false - the project file holds v1
    CHECK (project (dispatcher).at ("tempoBpm") == 120.0);

    SECTION ("switching back and forth creates no further versions and restores v2")
    {
        CHECK (call (dispatcher, "version.switch", {{"id", "v2"}}).count ("autoVersion") == 0);
        CHECK (state (dispatcher) == v2State);
        CHECK (project (dispatcher).at ("dirty") == true); // the project file still holds v1
        CHECK (call (dispatcher, "version.switch", {{"id", "v1"}}).count ("autoVersion") == 0);
        CHECK (project (dispatcher) == v1State);
        CHECK (versions (dispatcher).at ("versions").size() == 2);
    }

    SECTION ("the switch clears the undo history")
    {
        CHECK (call (dispatcher, "edit.undo") == json ({{"applied", false}}));
        CHECK (project (dispatcher) == v1State);
    }

    SECTION ("version.list reports both versions, oldest first, and the current one")
    {
        const auto list = versions (dispatcher);
        REQUIRE (list.at ("versions").size() == 2);
        CHECK (list.at ("versions")[0] == v1);
        CHECK (list.at ("versions")[1] == v2);
        CHECK (list.at ("current") == "v1");
    }

    SECTION ("versions are stored in the project folder's versions/ folder")
    {
        CHECK (folder.getChildFile ("versions/v1/project.tracktionedit").existsAsFile());
        CHECK (folder.getChildFile ("versions/v2/version.json").existsAsFile());
    }
}

TEST_CASE ("T-079 AC2 ten versions of a project with a 10 MB audio file grow the folder by less than 1 MB",
           "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());

    const auto wav = dir.file ("long.wav");
    REQUIRE (vibe::test::writeSineWav (wav, 110.0)); // 48 kHz mono 16-bit: ~10.6 MB
    REQUIRE (wav.getSize() > 10'000'000);

    const auto folder = dir.file ("Big.vibe");
    call (dispatcher, "project.new");
    const auto track = call (dispatcher, "track.create", {{"kind", "audio"}}).at ("track").at ("id");
    call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (wav)}, {"start", 0}});
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    const auto before = folderSize (folder);
    REQUIRE (before > 10'000'000);

    for (int i = 0; i < 10; ++i)
    {
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 100.0 + i}});
        call (dispatcher, "version.save", {{"name", "take " + std::to_string (i + 1)}});
    }
    REQUIRE (versions (dispatcher).at ("versions").size() == 10);

    const auto growth = folderSize (folder) - before;
    INFO ("folder growth: " << growth << " bytes");
    CHECK (growth < 1'000'000);
    CHECK (folderSize (folder.getChildFile ("versions")) < 1'000'000);
    // Audio is referenced, never copied: no audio file in versions/.
    CHECK (folder.getChildFile ("versions").findChildFiles (juce::File::findFiles, true, "*.wav").isEmpty());

    // A version still plays its audio from audio/: the clip is there after switching.
    call (dispatcher, "version.switch", {{"id", "v3"}});
    const auto switched = project (dispatcher);
    CHECK (switched.at ("tempoBpm") == 102.0);
    REQUIRE (switched.at ("tracks")[0].at ("clips").size() == 1);
    CHECK (switched.at ("tracks")[0].at ("clips")[0].at ("audioFile").get<std::string>().rfind ("audio/", 0) == 0);
}

TEST_CASE ("T-079 AC3 switching with unsaved changes creates an automatic version containing them", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    savedProject (dispatcher, dir);

    call (dispatcher, "version.save", {{"name", "base"}});
    const auto baseState = project (dispatcher);

    call (dispatcher, "transport.setTempo", {{"tempoBpm", 77.0}});
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Unsaved idea"}});
    const auto unsavedState = state (dispatcher);

    const auto switched = call (dispatcher, "version.switch", {{"id", "v1"}});
    REQUIRE (switched.contains ("autoVersion"));
    const auto autoVersion = switched.at ("autoVersion");
    CHECK (autoVersion.at ("id") == "v2");
    CHECK (autoVersion.at ("auto") == true);
    CHECK (autoVersion.at ("parent") == "v1");
    CHECK_FALSE (autoVersion.at ("name").get<std::string>().empty());
    CHECK (project (dispatcher) == baseState);

    const auto list = versions (dispatcher);
    REQUIRE (list.at ("versions").size() == 2);
    CHECK (list.at ("versions")[1] == autoVersion);

    // The automatic version holds the changes.
    CHECK (call (dispatcher, "version.switch", {{"id", "v2"}}).count ("autoVersion") == 0);
    CHECK (state (dispatcher) == unsavedState);
    CHECK (project (dispatcher).at ("tempoBpm") == 77.0);

    SECTION ("undoing back to the versioned state needs no automatic version")
    {
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 99.0}});
        call (dispatcher, "edit.undo");
        CHECK (call (dispatcher, "version.switch", {{"id", "v1"}}).count ("autoVersion") == 0);
        CHECK (versions (dispatcher).at ("versions").size() == 2);
    }

    SECTION ("a project saved (project.save) but not versioned also gets an automatic version")
    {
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 99.0}});
        call (dispatcher, "project.save");
        CHECK (project (dispatcher).at ("dirty") == false);
        const auto again = call (dispatcher, "version.switch", {{"id", "v1"}});
        REQUIRE (again.contains ("autoVersion"));
        CHECK (again.at ("autoVersion").at ("id") == "v3");
        CHECK (again.at ("autoVersion").at ("parent") == "v2");
        // v1 is not what the project file holds (tempo 99), so the switched project is dirty.
        CHECK (project (dispatcher).at ("dirty") == true);
    }
}

TEST_CASE ("T-079 AC4 versions survive closing and reopening the project", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    json listBefore;
    json v1State;
    json v2State;
    juce::File folder;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        folder = savedProject (dispatcher, dir);
        call (dispatcher, "version.save", {{"name", "first"}, {"note", "with a note"}});
        v1State = state (dispatcher);
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 140.0}});
        call (dispatcher, "version.save", {{"name", "faster"}});
        v2State = state (dispatcher);
        call (dispatcher, "project.save");
        listBefore = versions (dispatcher);
    } // the engine's dispatcher (and the project) are gone

    CommandDispatcher reopened (testEngine.engine());
    call (reopened, "project.open", {{"path", pathOf (folder)}});
    CHECK (versions (reopened) == listBefore);
    CHECK (versions (reopened).at ("current") == "v2");
    CHECK (state (reopened) == v2State);

    // The opened state is v2 (head.json), so switching needs no automatic version.
    const auto switched = call (reopened, "version.switch", {{"id", "v1"}});
    CHECK_FALSE (switched.contains ("autoVersion"));
    CHECK (state (reopened) == v1State);
    CHECK (project (reopened).at ("dirty") == true); // the project file holds v2

    call (reopened, "version.switch", {{"id", "v2"}});
    CHECK (project (reopened).at ("dirty") == false);
    CHECK (state (reopened) == v2State);

    SECTION ("changes saved to the project file after the last version are kept as an automatic version")
    {
        call (reopened, "transport.setTempo", {{"tempoBpm", 150.0}});
        call (reopened, "project.save");
        CommandDispatcher third (testEngine.engine());
        call (third, "project.open", {{"path", pathOf (folder)}});
        const auto result = call (third, "version.switch", {{"id", "v1"}});
        REQUIRE (result.contains ("autoVersion"));
        CHECK (result.at ("autoVersion").at ("parent") == "v2");
        call (third, "version.switch", {{"id", result.at ("autoVersion").at ("id")}});
        CHECK (project (third).at ("tempoBpm") == 150.0);
    }
}

TEST_CASE ("T-079 version commands: errors, flags and read-only access", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());

    CHECK (dispatcher.isMutating ("version.save"));
    CHECK (dispatcher.isMutating ("version.switch"));
    CHECK_FALSE (dispatcher.isMutating ("version.list"));

    CHECK (failingCode (dispatcher, "version.list") == ErrorCode::noProject);

    call (dispatcher, "project.new");
    CHECK (failingCode (dispatcher, "version.save", {{"name", "x"}}) == ErrorCode::noPath);
    CHECK (failingCode (dispatcher, "version.list") == ErrorCode::noPath);
    CHECK (failingCode (dispatcher, "version.switch", {{"id", "v1"}}) == ErrorCode::noPath);

    const auto folder = savedProject (dispatcher, dir);
    CHECK (versions (dispatcher) == json ({{"versions", json::array()}}));
    CHECK (failingCode (dispatcher, "version.save", {{"name", "   "}}) == ErrorCode::invalidParams);
    CHECK (failingCode (dispatcher, "version.save", {{"name", std::string (129, 'a')}}) == ErrorCode::invalidParams);
    CHECK (failingCode (dispatcher, "version.save", {{"name", "ok"}, {"note", std::string (4001, 'n')}}) ==
           ErrorCode::invalidParams);
    CHECK (failingCode (dispatcher, "version.save", json::object()) == ErrorCode::invalidParams);
    CHECK_FALSE (folder.getChildFile ("versions").exists()); // nothing written by the failures

    call (dispatcher, "version.save", {{"name", "  padded  "}, {"note", "  "}});
    const auto saved = versions (dispatcher).at ("versions")[0];
    CHECK (saved.at ("name") == "padded");
    CHECK_FALSE (saved.contains ("note"));

    const auto before = project (dispatcher);
    for (const auto* id : {"v2", "v0", "v01", "../v1", "1", "", "v1/..", "vx"})
    {
        const auto result = dispatcher.dispatch ("version.switch", {{"id", id}});
        INFO (id << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::versionNotFound);
        CHECK (result.error().data.at ("versionId") == id);
    }
    CHECK (project (dispatcher) == before);

    // An interrupted version (no version.json) is not listed and its id is not reused.
    REQUIRE (folder.getChildFile ("versions/v2").createDirectory().wasOk());
    CHECK (versions (dispatcher).at ("versions").size() == 1);
    CHECK (failingCode (dispatcher, "version.switch", {{"id", "v2"}}) == ErrorCode::versionNotFound);
    CHECK (call (dispatcher, "version.save", {{"name", "next"}}).at ("version").at ("id") == "v3");

    // Read-only connections may list but not save or switch.
    CHECK (dispatcher.dispatch ("version.list", json::object(), AccessLevel::read).ok());
    CHECK (dispatcher.dispatch ("version.save", {{"name", "x"}}, AccessLevel::read).error().code ==
           ErrorCode::permissionDenied);
    CHECK (dispatcher.dispatch ("version.switch", {{"id", "v1"}}, AccessLevel::read).error().code ==
           ErrorCode::permissionDenied);
}

TEST_CASE ("T-079 version.save keeps the undo history and does not save the project file", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    savedProject (dispatcher, dir);

    call (dispatcher, "transport.setTempo", {{"tempoBpm", 100.0}});
    call (dispatcher, "version.save", {{"name", "a"}});
    CHECK (project (dispatcher).at ("dirty") == true); // project.save was not called
    CHECK (call (dispatcher, "edit.undo").at ("applied") == true);
    CHECK (project (dispatcher).at ("tempoBpm") == 120.0);
}

TEST_CASE ("T-079 save as to another folder does not take the versions along", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    savedProject (dispatcher, dir);
    call (dispatcher, "version.save", {{"name", "a"}});

    const auto copy = dir.file ("Copy.vibe");
    call (dispatcher, "project.save", {{"path", pathOf (copy)}});
    CHECK (versions (dispatcher) == json ({{"versions", json::array()}}));
    CHECK_FALSE (copy.getChildFile ("versions").exists());
    CHECK (call (dispatcher, "version.save", {{"name", "b"}}).at ("version").count ("parent") == 0);
}

namespace
{
json readJson (const juce::File& file)
{
    return json::parse (file.loadFileAsString().toStdString());
}

/** Reopens `folder` in a new dispatcher, checks the opened tempo, switches to v1 and checks that the switch kept
    the opened state as an automatic version (the stale head did not count it as versioned). `headReadable`: the
    head still names the current version (v1), which becomes the automatic version's parent. */
void requireReopenedStateKeptOnSwitch (vibe::test::TestEngine& testEngine, const juce::File& folder, double openedTempo,
                                       bool headReadable)
{
    CommandDispatcher reopened (testEngine.engine());
    call (reopened, "project.open", {{"path", pathOf (folder)}});
    CHECK (project (reopened).at ("tempoBpm") == openedTempo);
    CHECK (versions (reopened).value ("current", "") == (headReadable ? "v1" : ""));

    const auto switched = call (reopened, "version.switch", {{"id", "v1"}});
    REQUIRE (switched.contains ("autoVersion"));
    CHECK (switched.at ("autoVersion").at ("auto") == true);
    CHECK (switched.at ("autoVersion").value ("parent", "") == (headReadable ? "v1" : ""));
    CHECK (project (reopened).at ("tempoBpm") == 120.0);

    call (reopened, "version.switch", {{"id", switched.at ("autoVersion").at ("id")}});
    CHECK (project (reopened).at ("tempoBpm") == openedTempo);
}
} // namespace

TEST_CASE ("T-079 a stale head.json never hides unversioned changes in the project file", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    juce::File folder;
    {
        CommandDispatcher dispatcher (testEngine.engine());
        folder = savedProject (dispatcher, dir);
        call (dispatcher, "version.save", {{"name", "v1"}});
        call (dispatcher, "project.save");
    }
    const auto headFile = folder.getChildFile ("versions/head.json");
    const auto editFile = folder.getChildFile ("project.tracktionedit");

    SECTION ("the head records the project file's hash and is trusted while it matches")
    {
        const auto head = readJson (headFile);
        CHECK (head.at ("current") == "v1");
        CHECK (head.at ("projectFileIsCurrent") == true);
        CHECK (head.at ("projectFileSha256").get<std::string>().size() == 64);

        CommandDispatcher reopened (testEngine.engine());
        call (reopened, "project.open", {{"path", pathOf (folder)}});
        call (reopened, "transport.setTempo", {{"tempoBpm", 150.0}});
        CHECK (call (reopened, "version.switch", {{"id", "v1"}}).count ("autoVersion") == 1);
        CHECK (call (reopened, "edit.undo") == json ({{"applied", false}}));

        CommandDispatcher again (testEngine.engine());
        call (again, "project.open", {{"path", pathOf (folder)}});
        CHECK (call (again, "version.switch", {{"id", "v1"}}).count ("autoVersion") == 0);
        CHECK (versions (again).at ("versions").size() == 2);
    }

    SECTION ("crash between the project file write and the head write: the reopened state is unversioned")
    {
        // The project file is replaced with a newer state while head.json still says it holds v1 - what a crash
        // after the project file's rename (or a file restored by a sync tool) leaves behind.
        {
            CommandDispatcher dispatcher (testEngine.engine());
            call (dispatcher, "project.open", {{"path", pathOf (folder)}});
            call (dispatcher, "transport.setTempo", {{"tempoBpm", 133.0}});
            const auto elsewhere = dir.file ("Elsewhere.vibe");
            call (dispatcher, "project.save", {{"path", pathOf (elsewhere)}});
            REQUIRE (elsewhere.getChildFile ("project.tracktionedit").copyFileTo (editFile));
        }
        REQUIRE (readJson (headFile).at ("projectFileIsCurrent") == true);

        requireReopenedStateKeptOnSwitch (testEngine, folder, 133.0, true);
    }

    SECTION ("a head without a project file hash (older build) is not trusted")
    {
        REQUIRE (headFile.replaceWithText (R"({"current": "v1", "projectFileIsCurrent": true})"));
        CommandDispatcher reopened (testEngine.engine());
        call (reopened, "project.open", {{"path", pathOf (folder)}});
        CHECK (versions (reopened).at ("current") == "v1");
        CHECK (call (reopened, "version.switch", {{"id", "v1"}}).count ("autoVersion") == 1);
    }

    SECTION ("project.save invalidates the head before it replaces the project file")
    {
        // Observe head.json at the moment the project file is replaced: a crash there must leave a head that
        // claims nothing about the project file.
        CommandDispatcher dispatcher (testEngine.engine());
        call (dispatcher, "project.open", {{"path", pathOf (folder)}});
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 133.0}});

        // Make the project file write fail (the Edit file is replaced by a non-empty directory), so the save
        // stops right after the invalidation.
        REQUIRE (editFile.deleteFile());
        REQUIRE (editFile.getChildFile ("blocker").create().wasOk());
        CHECK (failingCode (dispatcher, "project.save") == ErrorCode::ioError);
        const auto head = readJson (headFile);
        CHECK (head.at ("current") == "v1");
        CHECK (head.at ("projectFileIsCurrent") == false);
        CHECK_FALSE (head.contains ("projectFileSha256"));
    }

    SECTION ("a failed head write does not fail project.save and leaves the reopened state unversioned")
    {
        {
            CommandDispatcher dispatcher (testEngine.engine());
            call (dispatcher, "project.open", {{"path", pathOf (folder)}});
            call (dispatcher, "transport.setTempo", {{"tempoBpm", 133.0}});
            // head.json cannot be replaced: it is a non-empty directory now.
            REQUIRE (headFile.deleteFile());
            REQUIRE (headFile.getChildFile ("blocker").create().wasOk());
            call (dispatcher, "project.save"); // succeeds: the project file is written
            CHECK (project (dispatcher).at ("dirty") == false);
        }
        requireReopenedStateKeptOnSwitch (testEngine, folder, 133.0, false); // head.json cannot be read
    }
}

TEST_CASE ("T-079 save as into a folder holding another project's versions is refused", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());

    // An "incomplete save" folder (manifest, no Edit file) that holds another project's versions.
    const auto foreign = savedProject (dispatcher, dir, "Foreign.vibe");
    call (dispatcher, "version.save", {{"name", "theirs"}});
    REQUIRE (foreign.getChildFile ("project.tracktionedit").deleteFile());

    const auto mine = savedProject (dispatcher, dir, "Mine.vibe");
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 99.0}});
    const auto result = dispatcher.dispatch ("project.save", {{"path", pathOf (foreign)}});
    INFO (result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::invalidParams);
    CHECK_FALSE (foreign.getChildFile ("project.tracktionedit").exists()); // nothing written
    CHECK (foreign.getChildFile ("versions/v1/version.json").existsAsFile());
    CHECK (foreign.getChildFile ("versions/head.json").existsAsFile());

    // The project stays in its folder with its (empty) version list.
    CHECK (versions (dispatcher) == json ({{"versions", json::array()}}));
    CHECK (call (dispatcher, "project.save").at ("path") == pathOf (mine));

    SECTION ("an empty versions/ folder does not block the save")
    {
        REQUIRE (foreign.getChildFile ("versions").deleteRecursively());
        REQUIRE (foreign.getChildFile ("versions").createDirectory().wasOk());
        call (dispatcher, "project.save", {{"path", pathOf (foreign)}});
        CHECK (versions (dispatcher) == json ({{"versions", json::array()}}));
    }
}

TEST_CASE ("T-079 switching to a corrupt version fails with invalid_project and changes nothing", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto folder = savedProject (dispatcher, dir);
    call (dispatcher, "version.save", {{"name", "v1"}});
    const auto listBefore = versions (dispatcher);

    call (dispatcher, "transport.setTempo", {{"tempoBpm", 91.0}});
    const auto before = project (dispatcher);
    REQUIRE (before.at ("dirty") == true);

    REQUIRE (folder.getChildFile ("versions/v1/project.tracktionedit").replaceWithText ("<not an edit"));
    const auto result = dispatcher.dispatch ("version.switch", {{"id", "v1"}});
    INFO (result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::invalidProject);

    CHECK (versions (dispatcher) == listBefore); // no automatic version
    CHECK_FALSE (folder.getChildFile ("versions/v2").exists());
    CHECK (project (dispatcher) == before);                        // incl. dirty: true
    CHECK (call (dispatcher, "edit.undo").at ("applied") == true); // undo history kept
    CHECK (project (dispatcher).at ("tempoBpm") == 120.0);
}

TEST_CASE ("T-079 version.save fails with io_error when no 9-digit id is left", "[versions]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    const auto folder = savedProject (dispatcher, dir);
    REQUIRE (folder.getChildFile ("versions/v999999999").createDirectory().wasOk());

    CHECK (failingCode (dispatcher, "version.save", {{"name", "one too many"}}) == ErrorCode::ioError);
    CHECK_FALSE (folder.getChildFile ("versions/v1000000000").exists());
    CHECK (versions (dispatcher) == json ({{"versions", json::array()}}));
}
