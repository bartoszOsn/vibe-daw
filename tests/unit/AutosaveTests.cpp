// T-086: autosave and crash recovery (settings.get/set, recovery.list/restore/discard, vibe/recovery/Autosave.h).
// The process-kill scenario (AC1) is tests/rpc/test_recovery.py; these tests drive the autosave tick directly with an
// explicit clock (CommandDispatcher::runAutosave).

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/Paths.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/recovery/Autosave.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::AccessLevel;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::recovery::AutosaveOutcome;
using namespace std::chrono_literals;

namespace
{
using Clock = std::chrono::steady_clock;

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

/** project.get without `dirty` (the recovered state is dirty by definition) and `audioFolder` (a never-saved project
   has a new temporary folder after the restore). */
json state (CommandDispatcher& dispatcher)
{
    auto snapshot = call (dispatcher, "project.get");
    snapshot.erase ("dirty");
    snapshot.erase ("audioFolder");
    return snapshot;
}

/** Bytes of every file below `folder` except recovery/ (what autosave must never touch), by relative path. */
std::map<std::string, juce::MemoryBlock> userFiles (const juce::File& folder)
{
    std::map<std::string, juce::MemoryBlock> files;
    for (const auto& file : folder.findChildFiles (juce::File::findFiles, true, "*"))
    {
        const auto relative = file.getRelativePathFrom (folder);
        if (relative.startsWith ("recovery"))
            continue;
        juce::MemoryBlock bytes;
        REQUIRE (file.loadFileAsData (bytes));
        files[relative.toStdString()] = std::move (bytes);
    }
    return files;
}

juce::File recoveryRoot (const vibe::test::TempDir& stateDir)
{
    return stateDir.path().getChildFile ("Recovery");
}

/** An engine "process": a dispatcher with autosave enabled on a state folder. Destroying it is like the process
    ending without saving (the session lock is released, the recovery files stay). */
struct Session
{
    Session (tracktion::Engine& engine, const vibe::test::TempDir& stateDir, const juce::File& recoveryParent = {})
        : dispatcher (std::make_unique<CommandDispatcher> (engine))
    {
        dispatcher->enableAutosave (stateDir.path(), recoveryParent);
    }

    CommandDispatcher& operator*() { return *dispatcher; }

    std::unique_ptr<CommandDispatcher> dispatcher;
};

std::string trackId (const json& created)
{
    return created.at ("track").at ("id").get<std::string>();
}

/** A dead session's entry: a session that saved `folder` (if valid), made a change and wrote a copy, then ended. */
void leaveEntry (tracktion::Engine& engine, const vibe::test::TempDir& stateDir, const juce::File& folder,
                 const std::string& trackName)
{
    Session crashed (engine, stateDir);
    auto& dispatcher = *crashed;
    call (dispatcher, "project.new");
    if (folder != juce::File{})
        call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", trackName}});
    REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
}

json onlyEntry (CommandDispatcher& dispatcher)
{
    const auto entries = call (dispatcher, "recovery.list").at ("entries");
    REQUIRE (entries.size() == 1);
    return entries[0];
}

int entryFolders (const vibe::test::TempDir& stateDir)
{
    return recoveryRoot (stateDir).getNumberOfChildFiles (juce::File::findDirectories);
}

#if JUCE_LINUX
/** The file juce::InterProcessLock uses for a session's lock on Linux. */
juce::File lockFileOf (const std::string& id)
{
    juce::File folder ("/var/tmp");
    if (!folder.isDirectory())
        folder = juce::File ("/tmp");
    return folder.getChildFile ("VibeDAW-recovery-" + juce::String (id));
}
#endif
} // namespace

TEST_CASE ("T-086 AC2 autosave never overwrites the user's saved Edit file, manifest or versions", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    Session session (testEngine.engine(), stateDir);
    auto& dispatcher = *session;

    const auto folder = dir.file ("Song.vibe");
    call (dispatcher, "project.new");
    call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    call (dispatcher, "version.save", {{"name", "first"}}); // versions/ and versions/head.json exist now
    REQUIRE (folder.getChildFile ("versions/head.json").existsAsFile());
    const auto before = userFiles (folder);

    const auto t0 = Clock::now();
    call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Drums"}});
    call (dispatcher, "transport.setTempo", {{"tempoBpm", 97}});
    const auto expected = state (dispatcher);

    CHECK (dispatcher.runAutosave (t0 + 119s) == AutosaveOutcome::idle); // default interval: 120 s
    REQUIRE (dispatcher.runAutosave (t0 + 121s) == AutosaveOutcome::written);

    // The user's files are byte for byte as saved; the copy is in recovery/ only.
    CHECK (userFiles (folder) == before);
    const auto copies = folder.getChildFile ("recovery").findChildFiles (juce::File::findFiles, false, "*");
    REQUIRE (copies.size() == 1);
    CHECK (copies[0].getFileName().endsWith (".tracktionedit"));
    CHECK (copies[0].loadFileAsString() != folder.getChildFile ("project.tracktionedit").loadFileAsString());

    // A second copy (more changes, now by command count) still leaves the user's files alone.
    call (dispatcher, "settings.set", {{"autosave", {{"afterCommands", 2}}}});
    call (dispatcher, "track.rename",
          {{"trackId", trackId (call (dispatcher, "track.create", {{"kind", "midi"}}))}, {"name", "Bass"}});
    CHECK (dispatcher.runAutosave (Clock::now()) == AutosaveOutcome::written);
    CHECK (userFiles (folder) == before);
    CHECK (state (dispatcher) != expected);

    // The undo history and dirty flag are untouched by autosave.
    CHECK (call (dispatcher, "project.get").at ("dirty") == true);
    CHECK (call (dispatcher, "edit.getHistory").at ("canUndo") == true);
    call (dispatcher, "edit.undo"); // the rename is still the newest undo step
    CHECK (call (dispatcher, "project.get").at ("tracks").at (2).at ("name") != "Bass");
}

TEST_CASE ("T-086 AC3 settings.set is mutates:true, changes the interval and turns autosave off", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;

    SECTION ("schema flag, read-only refusal and defaults")
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        const auto* info = vibe::schema::findCommand ("settings.set");
        REQUIRE (info != nullptr);
        CHECK (info->mutates);
        CHECK_FALSE (info->undoable);
        CHECK (dispatcher.isMutating ("settings.set"));
        CHECK_FALSE (dispatcher.isMutating ("settings.get"));
        CHECK_FALSE (dispatcher.isMutating ("recovery.list"));
        CHECK (dispatcher.isMutating ("recovery.restore"));
        CHECK (dispatcher.isMutating ("recovery.discard"));

        const auto denied =
            dispatcher.dispatch ("settings.set", {{"autosave", {{"enabled", false}}}}, AccessLevel::read);
        REQUIRE_FALSE (denied.ok());
        CHECK (denied.error().code == ErrorCode::permissionDenied);
        CHECK (dispatcher.dispatch ("settings.get", json::object(), AccessLevel::read).ok());

        CHECK (call (dispatcher, "settings.get") ==
               json{{"autosave", {{"enabled", true}, {"intervalSeconds", 120}, {"afterCommands", 25}}}});
        CHECK (failingCode (dispatcher, "settings.set", {{"autosave", {{"intervalSeconds", 0}}}}) ==
               ErrorCode::invalidParams);
        CHECK (failingCode (dispatcher, "settings.set", {{"autosave", {{"afterCommands", -1}}}}) ==
               ErrorCode::invalidParams);
        CHECK (failingCode (dispatcher, "settings.set", {{"autosave", {{"intervalSeconds", 3601}}}}) ==
               ErrorCode::invalidParams);
    }

    SECTION ("the interval decides when a copy is written")
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        const auto changed = call (dispatcher, "settings.set", {{"autosave", {{"intervalSeconds", 10}}}});
        CHECK (changed.at ("autosave").at ("intervalSeconds") == 10);
        CHECK (changed.at ("autosave").at ("enabled") == true); // untouched fields keep their value

        call (dispatcher, "project.new");
        const auto t0 = Clock::now();
        call (dispatcher, "track.create", {{"kind", "midi"}});
        CHECK (dispatcher.runAutosave (t0 + 9s) == AutosaveOutcome::idle);
        CHECK (dispatcher.runAutosave (t0 + 11s) == AutosaveOutcome::written);
        CHECK (dispatcher.runAutosave (t0 + 30s) == AutosaveOutcome::idle); // nothing new since the copy
    }

    SECTION ("afterCommands writes a copy after that many changing commands")
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        call (dispatcher, "settings.set", {{"autosave", {{"afterCommands", 3}}}});
        call (dispatcher, "project.new");
        const auto now = Clock::now();
        call (dispatcher, "track.create", {{"kind", "midi"}});
        call (dispatcher, "track.create", {{"kind", "midi"}});
        call (dispatcher, "project.get"); // queries do not count
        CHECK (dispatcher.runAutosave (now) == AutosaveOutcome::idle);
        call (dispatcher, "track.create", {{"kind", "midi"}});
        CHECK (dispatcher.runAutosave (now) == AutosaveOutcome::written);
    }

    SECTION ("enabled: false writes nothing; the settings survive a restart")
    {
        {
            Session session (testEngine.engine(), stateDir);
            auto& dispatcher = *session;
            call (dispatcher, "settings.set",
                  {{"autosave", {{"enabled", false}, {"intervalSeconds", 30}, {"afterCommands", 0}}}});
            call (dispatcher, "project.new");
            call (dispatcher, "track.create", {{"kind", "midi"}});
            CHECK (dispatcher.runAutosave (Clock::now() + 1h) == AutosaveOutcome::idle);
            CHECK_FALSE (recoveryRoot (stateDir).exists());
        }
        Session restarted (testEngine.engine(), stateDir);
        CHECK (call (*restarted, "settings.get") ==
               json{{"autosave", {{"enabled", false}, {"intervalSeconds", 30}, {"afterCommands", 0}}}});
        CHECK (call (*restarted, "recovery.list").at ("entries").empty());
    }
}

TEST_CASE ("T-086 a saved project's recovered work is restored dirty and unversioned into its folder", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");
    json expected;
    juce::MemoryBlock savedEditFile;

    {
        Session crashed (testEngine.engine(), stateDir);
        auto& dispatcher = *crashed;
        call (dispatcher, "project.new");
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
        call (dispatcher, "project.save", {{"path", pathOf (folder)}});
        call (dispatcher, "version.save", {{"name", "v1"}}); // project file == v1 (head.json says so)
        call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Drums"}});
        call (dispatcher, "transport.setTempo", {{"tempoBpm", 133}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        // The running engine's own work is never offered.
        CHECK (call (dispatcher, "recovery.list").at ("entries").empty());
        expected = state (dispatcher);
        REQUIRE (folder.getChildFile ("project.tracktionedit").loadFileAsData (savedEditFile));
    } // "crash": no save

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    call (dispatcher, "project.new");
    const auto entries = call (dispatcher, "recovery.list").at ("entries");
    REQUIRE (entries.size() == 1);
    const auto& entry = entries[0];
    CHECK (entry.at ("name") == "Song");
    CHECK (entry.at ("projectPath") == pathOf (folder));
    CHECK (entry.at ("trackCount") == 2);
    CHECK_FALSE (entry.at ("savedAt").get<std::string>().empty());

    const auto restored = call (dispatcher, "recovery.restore", {{"id", entry.at ("id")}});
    CHECK (restored.at ("project").at ("dirty") == true);
    CHECK (state (dispatcher) == expected);
    CHECK (call (dispatcher, "project.get").at ("path") == pathOf (folder));

    juce::MemoryBlock editFileNow;
    REQUIRE (folder.getChildFile ("project.tracktionedit").loadFileAsData (editFileNow));
    CHECK (editFileNow == savedEditFile); // restoring does not write the project file

    // The entry now belongs to the restored project: not listed, kept until the project is saved.
    CHECK (call (dispatcher, "recovery.list").at ("entries").empty());
    CHECK (folder.getChildFile ("recovery").getNumberOfChildFiles (juce::File::findFiles) == 1);
    call (dispatcher, "project.save");
    CHECK_FALSE (folder.getChildFile ("recovery").exists());
    CHECK (recoveryRoot (stateDir).getNumberOfChildFiles (juce::File::findDirectories) == 0);
    CHECK (call (dispatcher, "project.get").at ("dirty") == false);
}

TEST_CASE ("T-086 restored work counts as unversioned (version.switch keeps it as an automatic version)", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");

    {
        Session crashed (testEngine.engine(), stateDir);
        auto& dispatcher = *crashed;
        call (dispatcher, "project.new");
        call (dispatcher, "project.save", {{"path", pathOf (folder)}});
        call (dispatcher, "version.save", {{"name", "v1"}});
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Lead"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
    }

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto id = call (dispatcher, "recovery.list").at ("entries").at (0).at ("id");
    call (dispatcher, "recovery.restore", {{"id", id}});
    REQUIRE (call (dispatcher, "version.list").at ("versions").size() == 1);
    call (dispatcher, "version.switch", {{"id", "v1"}});
    const auto versions = call (dispatcher, "version.list").at ("versions");
    REQUIRE (versions.size() == 2);
    CHECK (versions[1].at ("auto") == true);
}

TEST_CASE ("T-086 a never-saved project with audio is recovered with its audio and no folder", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto wav = dir.file ("tone.wav");
    REQUIRE (vibe::test::writeSineWav (wav, 0.5));
    json expected;

    {
        Session crashed (testEngine.engine(), stateDir);
        auto& dispatcher = *crashed;
        call (dispatcher, "project.new");
        const auto track = trackId (call (dispatcher, "track.create", {{"kind", "audio"}}));
        call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (wav)}, {"start", 0}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        expected = state (dispatcher);
    } // the staging folder with the audio goes away with the project here

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto entries = call (dispatcher, "recovery.list").at ("entries");
    REQUIRE (entries.size() == 1);
    CHECK (entries[0].at ("name") == "Untitled");
    CHECK_FALSE (entries[0].contains ("projectPath"));

    call (dispatcher, "recovery.restore", {{"id", entries[0].at ("id")}});
    CHECK (state (dispatcher) == expected);
    const auto project = call (dispatcher, "project.get");
    CHECK (project.at ("dirty") == true);
    CHECK_FALSE (project.contains ("path"));

    // The audio plays from the restored project's own store: saving it brings the file along.
    const auto folder = dir.file ("Recovered.vibe");
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    CHECK (folder.getChildFile ("audio").getNumberOfChildFiles (juce::File::findFiles) == 1);
    CHECK (recoveryRoot (stateDir).getNumberOfChildFiles (juce::File::findDirectories) == 0);
}

TEST_CASE ("T-086 recovery files go away after save, discard and project replacement", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");

    SECTION ("project.save removes the copy at once; undo back to the saved state too")
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        call (dispatcher, "project.new");
        call (dispatcher, "project.save", {{"path", pathOf (folder)}});
        call (dispatcher, "track.create", {{"kind", "midi"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        REQUIRE (folder.getChildFile ("recovery").isDirectory());
        call (dispatcher, "project.save");
        CHECK_FALSE (folder.getChildFile ("recovery").exists());
        CHECK (recoveryRoot (stateDir).getNumberOfChildFiles (juce::File::findDirectories) == 0);

        call (dispatcher, "track.create", {{"kind", "midi"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        call (dispatcher, "edit.undo");
        CHECK_FALSE (folder.getChildFile ("recovery").exists());
    }

    SECTION ("project.new drops the replaced project's copy")
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        call (dispatcher, "project.new");
        call (dispatcher, "track.create", {{"kind", "midi"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        REQUIRE (recoveryRoot (stateDir).getNumberOfChildFiles (juce::File::findDirectories) == 1);
        call (dispatcher, "project.new");
        CHECK (recoveryRoot (stateDir).getNumberOfChildFiles (juce::File::findDirectories) == 0);
    }

    SECTION ("recovery.discard deletes the entry; unknown ids are not_found")
    {
        {
            Session crashed (testEngine.engine(), stateDir);
            call (*crashed, "project.new");
            call (*crashed, "project.save", {{"path", pathOf (folder)}});
            call (*crashed, "track.create", {{"kind", "midi"}});
            REQUIRE ((*crashed).runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        }
        Session restarted (testEngine.engine(), stateDir);
        auto& dispatcher = *restarted;
        const auto id = call (dispatcher, "recovery.list").at ("entries").at (0).at ("id").get<std::string>();
        CHECK (failingCode (dispatcher, "recovery.discard", {{"id", "../../etc"}}) == ErrorCode::notFound);
        CHECK (failingCode (dispatcher, "recovery.restore", {{"id", std::string (32, 'a')}}) == ErrorCode::notFound);
        CHECK (call (dispatcher, "recovery.discard", {{"id", id}}).at ("discardedId") == id);
        CHECK (call (dispatcher, "recovery.list").at ("entries").empty());
        CHECK_FALSE (folder.getChildFile ("recovery").exists());
        CHECK (folder.getChildFile ("project.tracktionedit").existsAsFile());
        CHECK (failingCode (dispatcher, "recovery.discard", {{"id", id}}) == ErrorCode::notFound);
    }
}

TEST_CASE ("T-086 autosave waits while a live gesture is open", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;
    Session session (testEngine.engine(), stateDir);
    auto& dispatcher = *session;
    call (dispatcher, "project.new");
    const auto track = trackId (call (dispatcher, "track.create", {{"kind", "audio"}}));

    const auto gesture = [&] (double volume, const char* phase)
    {
        call (dispatcher, "mixer.setVolume",
              {{"trackId", track}, {"volumeDb", volume}, {"gesture", {{"id", "drag"}, {"phase", phase}}}});
    };
    gesture (-3, "begin");
    gesture (-6, "update");
    const auto later = Clock::now() + 121s;
    CHECK (dispatcher.runAutosave (later) == AutosaveOutcome::waitingForGesture);
    CHECK_FALSE (recoveryRoot (stateDir).exists());
    gesture (-9, "end");
    CHECK (dispatcher.runAutosave (later) == AutosaveOutcome::written);
}

TEST_CASE ("T-156 a recovery copy does not wait for a preview and does not contain it", "[autosave][humanize]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;
    std::string clip;
    const auto notesOf = [&] (CommandDispatcher& dispatcher)
    { return call (dispatcher, "notes.list", {{"clipId", clip}}).at ("notes"); };
    json original;
    {
        Session crashed (testEngine.engine(), stateDir);
        auto& dispatcher = *crashed;
        call (dispatcher, "project.new");
        const auto track = trackId (call (dispatcher, "track.create", {{"kind", "midi"}}));
        clip = call (dispatcher, "clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 4}})
                   .at ("clip")
                   .at ("id")
                   .get<std::string>();
        call (dispatcher, "notes.add",
              {{"clipId", clip}, {"notes", json::array ({{{"pitch", 60}, {"start", 1}, {"length", 1}}})}});
        original = notesOf (dispatcher);

        const auto preview = [&] (double amount, const char* phase)
        {
            call (dispatcher, "notes.humanize",
                  {{"clipId", clip}, {"amount", amount}, {"gesture", {{"id", "h"}, {"phase", phase}}}});
        };
        preview (1, "begin");
        const auto shown = notesOf (dispatcher);
        REQUIRE (shown != original);
        CHECK (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        CHECK (notesOf (dispatcher) == shown);
        preview (0, "end");
        preview (1, "begin"); // open when the session ends
    }

    Session restarted (testEngine.engine(), stateDir);
    const auto id = onlyEntry (*restarted).at ("id");
    call (*restarted, "recovery.restore", {{"id", id}});
    CHECK (notesOf (*restarted) == original);
}

TEST_CASE ("T-086 without enableAutosave nothing is written", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    call (dispatcher, "track.create", {{"kind", "midi"}});
    CHECK (dispatcher.runAutosave (Clock::now() + 1h) == AutosaveOutcome::idle);
    CHECK (call (dispatcher, "recovery.list").at ("entries").empty());
    // Settings still work (in memory only).
    CHECK (call (dispatcher, "settings.set", {{"autosave", {{"intervalSeconds", 5}}}})
               .at ("autosave")
               .at ("intervalSeconds") == 5);
}

TEST_CASE ("T-086 recovery.restore never replaces unsaved changes unless discardCurrent is passed", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;
    leaveEntry (testEngine.engine(), stateDir, {}, "Rescued");

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    call (dispatcher, "project.new");
    call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Agent work"}}); // e.g. an agent's edit
    const auto current = state (dispatcher);
    const auto id = onlyEntry (dispatcher).at ("id");

    const auto refused = dispatcher.dispatch ("recovery.restore", {{"id", id}});
    REQUIRE_FALSE (refused.ok());
    CHECK (refused.error().code == ErrorCode::invalidParams);
    CHECK (refused.error().data.at ("path") == "params.discardCurrent");
    CHECK (state (dispatcher) == current); // nothing replaced
    CHECK (call (dispatcher, "project.get").at ("dirty") == true);
    CHECK (onlyEntry (dispatcher).at ("id") == id); // the entry is still offered

    CHECK (failingCode (dispatcher, "recovery.restore", {{"id", id}, {"discardCurrent", false}}) ==
           ErrorCode::invalidParams);
    const auto restored = call (dispatcher, "recovery.restore", {{"id", id}, {"discardCurrent", true}});
    CHECK (restored.at ("project").at ("tracks").at (0).at ("name") == "Rescued");
}

TEST_CASE ("T-086 an entry whose project file was saved later is restored without its folder", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    vibe::test::TempDir otherStateDir;
    const auto folder = dir.file ("Song.vibe");
    leaveEntry (testEngine.engine(), stateDir, folder, "Old idea");

    {
        Session fresh (testEngine.engine(), stateDir);
        const auto entry = onlyEntry (*fresh);
        CHECK (entry.at ("projectFileNewer") == false);
        CHECK (entry.at ("projectPath") == pathOf (folder));
    }

    // Another engine (other state folder: it does not know the entry) saves newer work into the project file.
    {
        Session other (testEngine.engine(), otherStateDir);
        call (*other, "project.open", {{"path", pathOf (folder)}});
        call (*other, "track.create", {{"kind", "audio"}, {"name", "Newer work"}});
        call (*other, "project.save");
    }
    juce::MemoryBlock newerFile;
    REQUIRE (folder.getChildFile ("project.tracktionedit").loadFileAsData (newerFile));

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto entry = onlyEntry (dispatcher);
    CHECK (entry.at ("projectFileNewer") == true);
    CHECK (entry.at ("projectPath") == pathOf (folder)); // still tells where it came from

    const auto restored = call (dispatcher, "recovery.restore", {{"id", entry.at ("id")}});
    const auto& project = restored.at ("project");
    CHECK (project.at ("dirty") == true);
    CHECK_FALSE (project.contains ("path")); // not bound to the folder: a save needs a new path
    REQUIRE (project.at ("tracks").size() == 1);
    CHECK (project.at ("tracks").at (0).at ("name") == "Old idea");
    CHECK (failingCode (dispatcher, "project.save") == ErrorCode::noPath);

    juce::MemoryBlock fileNow;
    REQUIRE (folder.getChildFile ("project.tracktionedit").loadFileAsData (fileNow));
    CHECK (fileNow == newerFile);

    // The next copy is a never-saved project's copy: the stale one in the project folder goes away.
    call (dispatcher, "track.create", {{"kind", "midi"}});
    REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
    CHECK_FALSE (folder.getChildFile ("recovery").exists());
    const auto copy = dir.file ("Old idea.vibe");
    call (dispatcher, "project.save", {{"path", pathOf (copy)}});
    CHECK (entryFolders (stateDir) == 0);
    juce::MemoryBlock fileAtEnd; // loadFileAsData appends
    REQUIRE (folder.getChildFile ("project.tracktionedit").loadFileAsData (fileAtEnd));
    CHECK (fileAtEnd == newerFile);
}

TEST_CASE ("T-086 M1 a crash while the copy moves to another location never loses the entry", "[autosave]")
{
    using WriteStep = vibe::recovery::AutosaveManager::WriteStep;
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    vibe::test::TempDir otherStateDir;
    const auto folder = dir.file ("Song.vibe");
    leaveEntry (testEngine.engine(), stateDir, folder, "Old idea");
    {
        Session other (testEngine.engine(), otherStateDir); // makes the entry projectFileNewer
        call (*other, "project.open", {{"path", pathOf (folder)}});
        call (*other, "track.create", {{"kind", "audio"}, {"name", "Newer work"}});
        call (*other, "project.save");
    }

    const auto crashAt = GENERATE (WriteStep::copyWritten, WriteStep::entryWritten);
    CAPTURE (crashAt == WriteStep::copyWritten ? "copyWritten" : "entryWritten");
    std::string id;
    {
        Session crashing (testEngine.engine(), stateDir);
        auto& dispatcher = *crashing;
        id = onlyEntry (dispatcher).at ("id").get<std::string>();
        call (dispatcher, "recovery.restore", {{"id", id}});
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "After restore"}});
        // The first copy after the restore moves from <project>/recovery/ to the entry folder; the process dies at
        // `crashAt` (the hook stays armed, so the final copy at destruction stops there too).
        dispatcher.context().autosave().crashPointForTests = [crashAt] (WriteStep step) { return step == crashAt; };
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::failed);
        CHECK (folder.getChildFile ("recovery").getChildFile (juce::String (id) + ".tracktionedit").existsAsFile());
    }

    // The next engine start (cleanUp) keeps the entry, and it restores a complete state.
    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto entry = onlyEntry (dispatcher);
    CHECK (entry.at ("id") == id);
    const auto restored = call (dispatcher, "recovery.restore", {{"id", id}});
    const auto& project = restored.at ("project");
    CHECK_FALSE (project.contains ("path")); // never bound to the folder with the newer project file
    std::vector<std::string> names;
    for (const auto& track : project.at ("tracks"))
        names.push_back (track.at ("name").get<std::string>());
    if (crashAt == WriteStep::copyWritten)
    {
        // recovery.json still points at the previous copy: the state before the crash's copy.
        CHECK (entry.at ("projectFileNewer") == true);
        CHECK (entry.at ("projectPath") == pathOf (folder));
        CHECK (names == std::vector<std::string>{"Old idea"});
    }
    else
    {
        // recovery.json points at the new copy (a never-saved project's copy in the entry folder).
        CHECK_FALSE (entry.contains ("projectPath"));
        CHECK (names == std::vector<std::string>{"Old idea", "After restore"});
    }
}

TEST_CASE ("T-086 M1 an entry whose project copy is missing but whose entry folder holds a copy is kept", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");
    {
        Session saver (testEngine.engine(), stateDir);
        call (*saver, "project.new");
        call (*saver, "project.save", {{"path", pathOf (folder)}});
    }
    leaveEntry (testEngine.engine(), stateDir, juce::File{}, "Unsaved idea"); // copy in the entry folder
    REQUIRE (entryFolders (stateDir) == 1);
    const auto entryFolder = recoveryRoot (stateDir).findChildFiles (juce::File::findDirectories, false, "*")[0];
    const auto entryFile = entryFolder.getChildFile ("recovery.json");
    // On-disk state of an entry whose recovery.json still names the project folder (whose recovery/ copy is gone)
    // while the entry folder holds the moved copy.
    auto metadata = json::parse (entryFile.loadFileAsString().toStdString());
    metadata["projectPath"] = pathOf (folder);
    REQUIRE (entryFile.replaceWithText (metadata.dump (2)));
    REQUIRE (folder.isDirectory());
    REQUIRE_FALSE (folder.getChildFile ("recovery").exists());

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    CHECK (entryFolders (stateDir) == 1); // engine start kept it
    const auto entry = onlyEntry (dispatcher);
    CHECK_FALSE (entry.contains ("projectPath")); // offered as never-saved work
    const auto restored = call (dispatcher, "recovery.restore", {{"id", entry.at ("id")}});
    CHECK_FALSE (restored.at ("project").contains ("path"));
    REQUIRE (restored.at ("project").at ("tracks").size() == 1);
    CHECK (restored.at ("project").at ("tracks").at (0).at ("name") == "Unsaved idea");
}

TEST_CASE ("T-086 saving a project keeps dead sessions' entries for its folder (deferred work is never lost)",
           "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto song = dir.file ("Song.vibe");
    const auto other = dir.file ("Other.vibe");
    leaveEntry (testEngine.engine(), stateDir, song, "Song idea");
    leaveEntry (testEngine.engine(), stateDir, other, "Other idea");

    std::string songEntryId;
    {
        Session restarted (testEngine.engine(), stateDir);
        auto& dispatcher = *restarted;
        const auto entries = call (dispatcher, "recovery.list").at ("entries");
        REQUIRE (entries.size() == 2);
        for (const auto& entry : entries)
            if (entry.at ("projectPath") == pathOf (song))
                songEntryId = entry.at ("id").get<std::string>();
        REQUIRE_FALSE (songEntryId.empty());

        // "Later", then the user opens Song normally, edits and saves it (an MCP agent may do the same).
        call (dispatcher, "project.open", {{"path", pathOf (song)}});
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Saved work"}});
        call (dispatcher, "project.save");

        const auto after = call (dispatcher, "recovery.list").at ("entries");
        REQUIRE (after.size() == 2); // nothing deleted
        for (const auto& entry : after)
            CHECK (entry.at ("projectFileNewer") == (entry.at ("id") == songEntryId));
        CHECK (
            song.getChildFile ("recovery").getChildFile (juce::String (songEntryId) + ".tracktionedit").existsAsFile());
        CHECK (entryFolders (stateDir) == 2);
    } // quit (clean: nothing of its own to recover)

    // Still offered after a restart, and restorable without its folder (the saved file is never overwritten).
    Session again (testEngine.engine(), stateDir);
    auto& dispatcher = *again;
    juce::MemoryBlock savedFile;
    REQUIRE (song.getChildFile ("project.tracktionedit").loadFileAsData (savedFile));
    const auto restored = call (dispatcher, "recovery.restore", {{"id", songEntryId}});
    const auto& project = restored.at ("project");
    CHECK_FALSE (project.contains ("path"));
    REQUIRE (project.at ("tracks").size() == 1);
    CHECK (project.at ("tracks").at (0).at ("name") == "Song idea");
    CHECK (failingCode (dispatcher, "project.save") == ErrorCode::noPath);
    juce::MemoryBlock fileNow;
    REQUIRE (song.getChildFile ("project.tracktionedit").loadFileAsData (fileNow));
    CHECK (fileNow == savedFile);
}

TEST_CASE ("T-086 the copy records the project file its state is based on, not the file at write time", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    vibe::test::TempDir otherStateDir;
    const auto song = dir.file ("Song.vibe");
    {
        CommandDispatcher creator (testEngine.engine());
        call (creator, "project.new");
        call (creator, "project.save", {{"path", pathOf (song)}});
    }

    SECTION ("opened (not saved) by this engine: the base is the file it read; a restored entry keeps it")
    {
        {
            Session crashed (testEngine.engine(), stateDir);
            call (*crashed, "project.open", {{"path", pathOf (song)}});
            call (*crashed, "track.create", {{"kind", "midi"}, {"name", "Opened"}});
            REQUIRE ((*crashed).runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        }
        {
            Session restarted (testEngine.engine(), stateDir);
            auto& dispatcher = *restarted;
            const auto entry = onlyEntry (dispatcher);
            CHECK (entry.at ("projectFileNewer") == false);
            call (dispatcher, "recovery.restore", {{"id", entry.at ("id")}});
            CHECK (call (dispatcher, "project.get").at ("path") == pathOf (song));
            call (dispatcher, "track.create", {{"kind", "midi"}});
            REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        } // crashes again
        Session third (testEngine.engine(), stateDir);
        const auto entry = onlyEntry (*third);
        CHECK (entry.at ("projectFileNewer") == false);
        CHECK (entry.at ("trackCount") == 2);
    }

    SECTION ("another engine saves the folder between this session's copies: the entry is projectFileNewer")
    {
        {
            Session crashed (testEngine.engine(), stateDir);
            auto& dispatcher = *crashed;
            call (dispatcher, "project.open", {{"path", pathOf (song)}});
            call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Mine"}});
            REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);

            {
                Session other (testEngine.engine(), otherStateDir);
                call (*other, "project.open", {{"path", pathOf (song)}});
                call (*other, "track.create", {{"kind", "audio"}, {"name", "Theirs"}});
                call (*other, "project.save");
            }

            // The next copy is written after the other engine's save; it is still based on the file read at open.
            call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Mine too"}});
            REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        } // crash
        juce::MemoryBlock newerFile;
        REQUIRE (song.getChildFile ("project.tracktionedit").loadFileAsData (newerFile));

        Session restarted (testEngine.engine(), stateDir);
        auto& dispatcher = *restarted;
        const auto entry = onlyEntry (dispatcher);
        CHECK (entry.at ("projectFileNewer") == true);
        const auto restored = call (dispatcher, "recovery.restore", {{"id", entry.at ("id")}});
        CHECK_FALSE (restored.at ("project").contains ("path"));
        juce::MemoryBlock fileNow;
        REQUIRE (song.getChildFile ("project.tracktionedit").loadFileAsData (fileNow));
        CHECK (fileNow == newerFile);
    }
}

TEST_CASE ("T-086 a stale entry with audio is restored with only the audio its Edit references", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    vibe::test::TempDir otherStateDir;
    const auto song = dir.file ("Song.vibe");
    const auto used = dir.file ("used.wav");
    const auto unused = dir.file ("unused.wav");
    REQUIRE (vibe::test::writeSineWav (used, 0.5, 440.0));
    REQUIRE (vibe::test::writeSineWav (unused, 0.5, 220.0));
    json expected;

    {
        Session crashed (testEngine.engine(), stateDir);
        auto& dispatcher = *crashed;
        call (dispatcher, "project.new");
        const auto track = trackId (call (dispatcher, "track.create", {{"kind", "audio"}}));
        call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (used)}, {"start", 0}});
        const auto take =
            call (dispatcher, "clip.importAudio", {{"trackId", track}, {"filePath", pathOf (unused)}, {"start", 8}});
        call (dispatcher, "clip.delete", {{"clipId", take.at ("clip").at ("id")}}); // an unreferenced take
        call (dispatcher, "project.save", {{"path", pathOf (song)}});
        REQUIRE (song.getChildFile ("audio").getNumberOfChildFiles (juce::File::findFiles) == 2);
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "Unsaved"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        expected = state (dispatcher);
    } // crash

    {
        Session other (testEngine.engine(), otherStateDir);
        call (*other, "project.open", {{"path", pathOf (song)}});
        call (*other, "track.create", {{"kind", "midi"}, {"name", "Newer"}});
        call (*other, "project.save");
    }

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto entry = onlyEntry (dispatcher);
    REQUIRE (entry.at ("projectFileNewer") == true);
    const auto id = entry.at ("id").get<std::string>();
    call (dispatcher, "recovery.restore", {{"id", id}});
    expected.erase ("path");
    expected.erase ("name");                // without a folder the project is unnamed
    CHECK (state (dispatcher) == expected); // the clip and its audio file name are as before

    const auto staging = dispatcher.context().project()->stagingRoot().getChildFile ("audio");
    const auto stagedFiles = staging.findChildFiles (juce::File::findFiles, false, "*");
    REQUIRE (stagedFiles.size() == 1); // the referenced file only, not the unused take
    const auto& clip = expected.at ("tracks").at (0).at ("clips").at (0);
    CHECK ("audio/" + stagedFiles[0].getFileName().toStdString() == clip.at ("audioFile").get<std::string>());

    // The entry folder already has it (a hard link here: same file system), so the first autosave copies nothing.
    const auto entryAudio = recoveryRoot (stateDir)
                                .getChildFile (juce::String (id))
                                .getChildFile ("audio")
                                .getChildFile (stagedFiles[0].getFileName());
    REQUIRE (entryAudio.existsAsFile());
    CHECK (std::filesystem::equivalent (stagedFiles[0].getFullPathName().toStdString(),
                                        entryAudio.getFullPathName().toStdString()));
    call (dispatcher, "track.create", {{"kind", "midi"}});
    REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
    CHECK (std::filesystem::equivalent (stagedFiles[0].getFullPathName().toStdString(),
                                        entryAudio.getFullPathName().toStdString()));
    CHECK (entryAudio.getParentDirectory().getNumberOfChildFiles (juce::File::findFiles) == 1);

    // A crash now still recovers the audio (the entry is a never-saved project's entry with its own audio).
    const auto copy = dir.file ("Rescued.vibe");
    call (dispatcher, "project.save", {{"path", pathOf (copy)}});
    CHECK (copy.getChildFile ("audio").getNumberOfChildFiles (juce::File::findFiles) == 1);
}

TEST_CASE ("T-086 recovery.list deletes nothing; the clean-up runs at engine start", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;
    Session running (testEngine.engine(), stateDir);
    const auto incomplete = recoveryRoot (stateDir).getChildFile (juce::String (std::string (32, 'a')));
    REQUIRE (incomplete.getChildFile ("audio").createDirectory());

    CHECK (call (*running, "recovery.list").at ("entries").empty());
    CHECK (incomplete.isDirectory()); // a read-only query

    Session restarted (testEngine.engine(), stateDir);
    CHECK_FALSE (incomplete.exists());
}

#if JUCE_LINUX
TEST_CASE ("T-086 the session lock file is deleted when the session ends", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");

    std::string id;
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        call (dispatcher, "project.new");
        call (dispatcher, "project.save", {{"path", pathOf (folder)}});
        call (dispatcher, "track.create", {{"kind", "midi"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        const auto first = dispatcher.context().autosave().sessionId();
        REQUIRE (first);
        CHECK (lockFileOf (*first).existsAsFile());
        call (dispatcher, "project.save"); // clean: the session ends
        CHECK_FALSE (lockFileOf (*first).exists());

        call (dispatcher, "track.create", {{"kind", "midi"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        id = dispatcher.context().autosave().sessionId().value_or ("");
        REQUIRE (lockFileOf (id).existsAsFile());
    } // shutdown: the entry stays, the lock file goes
    CHECK_FALSE (lockFileOf (id).exists());

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    CHECK (onlyEntry (dispatcher).at ("id") == id);
    call (dispatcher, "recovery.discard", {{"id", id}});
    CHECK_FALSE (lockFileOf (id).exists());
}
#endif

TEST_CASE ("T-086 dead entries that can never be offered are cleaned up", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto song = dir.file ("Song.vibe");
    const auto old = juce::Time::getCurrentTime() - juce::RelativeTime::days (31);

    SECTION ("an entry folder without recovery.json (crash during the first write)")
    {
        const auto incomplete = recoveryRoot (stateDir).getChildFile (juce::String (std::string (32, 'a')));
        REQUIRE (incomplete.getChildFile ("audio").createDirectory());
        REQUIRE (incomplete.getChildFile (".recovery_temp1234.json").create());
        Session session (testEngine.engine(), stateDir);
        CHECK (call (*session, "recovery.list").at ("entries").empty());
        CHECK_FALSE (incomplete.exists());
    }

    SECTION ("an entry of a newer format is kept")
    {
        const auto newer = recoveryRoot (stateDir).getChildFile (juce::String (std::string (32, 'b')));
        REQUIRE (newer.createDirectory());
        REQUIRE (newer.getChildFile ("recovery.json")
                     .replaceWithText (R"({"format": "vibe-recovery", "formatVersion": 3, "id": ")" +
                                       juce::String (std::string (32, 'b')) + "\"}"));
        Session session (testEngine.engine(), stateDir);
        CHECK (call (*session, "recovery.list").at ("entries").empty());
        CHECK (newer.getChildFile ("recovery.json").existsAsFile());
    }

    SECTION ("an entry whose copy was deleted while the project folder is still there")
    {
        leaveEntry (testEngine.engine(), stateDir, song, "Lead");
        REQUIRE (song.getChildFile ("recovery").deleteRecursively());
        Session session (testEngine.engine(), stateDir);
        CHECK (call (*session, "recovery.list").at ("entries").empty());
        CHECK (entryFolders (stateDir) == 0);
    }

    SECTION ("an entry whose project folder is missing is kept for a while, then deleted")
    {
        leaveEntry (testEngine.engine(), stateDir, song, "Lead");
        const auto moved = dir.file ("Moved.vibe");
        REQUIRE (song.moveFileTo (moved));
        {
            Session session (testEngine.engine(), stateDir);
            CHECK (call (*session, "recovery.list").at ("entries").empty());
            CHECK (entryFolders (stateDir) == 1); // the folder may come back
        }
        REQUIRE (moved.moveFileTo (song));
        {
            Session session (testEngine.engine(), stateDir);
            CHECK (call (*session, "recovery.list").at ("entries").size() == 1);
        }
        REQUIRE (song.moveFileTo (moved));
        const auto entryFile =
            recoveryRoot (stateDir).findChildFiles (juce::File::findDirectories, false, "*")[0].getChildFile (
                "recovery.json");
        REQUIRE (entryFile.setLastModificationTime (old));
        Session session (testEngine.engine(), stateDir);
        CHECK (call (*session, "recovery.list").at ("entries").empty());
        CHECK (entryFolders (stateDir) == 0);
    }

    SECTION ("leftover temporary files and old orphaned copies in a project's recovery/ folder")
    {
        leaveEntry (testEngine.engine(), stateDir, song, "Lead");
        const auto recovery = song.getChildFile ("recovery");
        const auto temp =
            recovery.getChildFile ("." + juce::String (std::string (32, 'c')) + "_temp1a2b.tracktionedit");
        const auto freshOrphan = recovery.getChildFile (juce::String (std::string (32, 'd')) + ".tracktionedit");
        const auto oldOrphan = recovery.getChildFile (juce::String (std::string (32, 'e')) + ".tracktionedit");
        const auto unrelated = recovery.getChildFile ("notes.txt");
        for (const auto& file : {temp, freshOrphan, oldOrphan, unrelated})
            REQUIRE (file.replaceWithText ("x"));
        REQUIRE (oldOrphan.setLastModificationTime (old));

        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        const auto entry = onlyEntry (dispatcher); // the start cleaned up the listed project's recovery/ folder
        CHECK_FALSE (temp.exists());
        CHECK (freshOrphan.existsAsFile()); // may be another state folder's work
        CHECK_FALSE (oldOrphan.exists());
        CHECK (unrelated.existsAsFile());
        CHECK (recovery.getChildFile (entry.at ("id").get<std::string>() + ".tracktionedit").existsAsFile());
    }
}

TEST_CASE ("T-086 a clean shutdown writes a final copy of changes the last copy does not hold", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;
    json expected;
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        call (dispatcher, "project.new");
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "First"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        call (dispatcher, "track.create", {{"kind", "midi"}, {"name", "After the copy"}});
        CHECK (dispatcher.runAutosave (Clock::now()) == AutosaveOutcome::idle); // not due yet
        expected = state (dispatcher);
    } // quit without saving

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto entry = onlyEntry (dispatcher);
    CHECK (entry.at ("trackCount") == 2);
    call (dispatcher, "recovery.restore", {{"id", entry.at ("id")}});
    CHECK (state (dispatcher) == expected);
}

TEST_CASE ("T-086 a clean shutdown without unsaved changes leaves nothing to recover", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    {
        Session session (testEngine.engine(), stateDir);
        call (*session, "project.new");
        call (*session, "track.create", {{"kind", "midi"}});
        call (*session, "project.save", {{"path", pathOf (dir.file ("Song.vibe"))}});
    }
    Session restarted (testEngine.engine(), stateDir);
    CHECK (call (*restarted, "recovery.list").at ("entries").empty());
    CHECK (entryFolders (stateDir) == 0);
}

TEST_CASE ("T-086 turning autosave off removes the session's copy", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;
    {
        Session session (testEngine.engine(), stateDir);
        auto& dispatcher = *session;
        call (dispatcher, "project.new");
        call (dispatcher, "track.create", {{"kind", "midi"}});
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        REQUIRE (entryFolders (stateDir) == 1);

        call (dispatcher, "settings.set", {{"autosave", {{"enabled", false}}}});
        CHECK (entryFolders (stateDir) == 0);
        CHECK_FALSE (dispatcher.context().autosave().sessionId());

        // On again: the unsaved changes get a copy after an interval, without another command.
        call (dispatcher, "settings.set", {{"autosave", {{"enabled", true}}}});
        CHECK (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
        CHECK (entryFolders (stateDir) == 1);
        call (dispatcher, "settings.set", {{"autosave", {{"enabled", false}}}});
    } // off at shutdown: no final copy either
    Session restarted (testEngine.engine(), stateDir);
    CHECK (call (*restarted, "recovery.list").at ("entries").empty());
}

TEST_CASE ("T-086 Recovery/ can live outside the settings folder (Windows: local app data)", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir stateDir;
    vibe::test::TempDir localDir;

    const auto prefs = stateDir.path();
    CHECK (vibe::recovery::defaultRecoveryParent (prefs, true) == prefs); // --settings-dir: everything there
#if JUCE_WINDOWS
    CHECK (vibe::recovery::defaultRecoveryParent (prefs, false).getFileName() == prefs.getFileName());
    CHECK (vibe::recovery::defaultRecoveryParent (prefs, false) != prefs);
#else
    CHECK (vibe::recovery::defaultRecoveryParent (prefs, false) == prefs);
#endif

    {
        Session session (testEngine.engine(), stateDir, localDir.path());
        call (*session, "settings.set", {{"autosave", {{"intervalSeconds", 30}}}});
        call (*session, "project.new");
        call (*session, "track.create", {{"kind", "midi"}});
        REQUIRE ((*session).runAutosave (Clock::now() + 31s) == AutosaveOutcome::written);
    }
    CHECK (stateDir.file ("vibe-settings.json").existsAsFile());
    CHECK_FALSE (recoveryRoot (stateDir).exists());
    CHECK (localDir.file ("Recovery").getNumberOfChildFiles (juce::File::findDirectories) == 1);
    Session restarted (testEngine.engine(), stateDir, localDir.path());
    CHECK (call (*restarted, "recovery.list").at ("entries").size() == 1);
}

namespace
{
/** T-108: a dead session's entry for the project saved in `folder` with one audio track (its id returned), whose
    takes.json lists `takes` (trackId, file) as recordings in progress. */
std::string leaveEntryWithTakes (tracktion::Engine& engine, const vibe::test::TempDir& stateDir,
                                 const juce::File& folder,
                                 const std::vector<std::pair<std::string, std::string>>& takes)
{
    std::string track;
    {
        Session crashed (engine, stateDir);
        auto& dispatcher = *crashed;
        call (dispatcher, "project.new");
        call (dispatcher, "project.save", {{"path", pathOf (folder)}});
        track = trackId (call (dispatcher, "track.create", {{"kind", "audio"}, {"name", "Voice"}}));
        REQUIRE (dispatcher.runAutosave (Clock::now() + 121s) == AutosaveOutcome::written);
    }
    const auto entries = recoveryRoot (stateDir).findChildFiles (juce::File::findDirectories, false);
    REQUIRE (entries.size() == 1);
    auto list = json::array();
    for (const auto& [id, file] : takes)
        list.push_back ({{"trackId", id.empty() ? track : id},
                         {"trackName", "Voice"},
                         {"startSeconds", 1.0},
                         {"startBeat", 2.0},
                         {"file", file}});
    const json takesJson{{"format", vibe::recovery::recoveryFiles::takesFormatName},
                         {"formatVersion", vibe::recovery::recoveryFiles::takesFormatVersion},
                         {"takes", list}};
    REQUIRE (entries[0].getChildFile (vibe::recovery::recoveryFiles::takesFileName).replaceWithText (takesJson.dump()));
    return track;
}

/** A file that is no WAV file (what a crash before the writer's first flush may leave). */
juce::File writeGarbage (const juce::File& file)
{
    REQUIRE (file.getParentDirectory().createDirectory().wasOk());
    REQUIRE (file.replaceWithText ("not a wav file"));
    return file;
}

/** Removes a folder when it goes out of scope. */
struct ScopedFolder
{
    explicit ScopedFolder (juce::File f)
        : folder (std::move (f))
    {
        REQUIRE (folder.createDirectory().wasOk());
    }
    ~ScopedFolder() { folder.deleteRecursively(); }
    ScopedFolder (const ScopedFolder&) = delete;
    ScopedFolder& operator= (const ScopedFolder&) = delete;
    juce::File folder;
};
} // namespace

TEST_CASE ("T-108 review 2 takes.json is trusted only for recordings in the entry's audio folders", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");
    const auto audio = folder.getChildFile ("audio");
    const auto other = dir.file ("Other.vibe").getChildFile ("audio");
    const ScopedFolder staging (
        vibe::temporaryDirectory().getChildFile ("vibe-unsaved-t108-" + juce::Uuid().toString()));
    const ScopedFolder nested (vibe::temporaryDirectory().getChildFile ("t108-" + juce::Uuid().toString()));

    // Allowed: the project's audio folder and a staging folder's audio folder.
    const auto own = audio.getChildFile ("recording_1.wav");
    const auto staged = staging.folder.getChildFile ("audio").getChildFile ("recording_2.wav");
    // Refused: another project's recording, traversal, symbolic links, a staging folder not directly in temp.
    const auto foreign = other.getChildFile ("recording_3.wav");
    // (juce::File would resolve the `..`: takes.json holds the raw path.)
    const auto traversal = pathOf (other) + "/../../Song.vibe/audio/recording_4.wav";
    const auto linkTarget = other.getChildFile ("recording_5.wav");
    const auto linkFile = audio.getChildFile ("recording_6.wav");
    const auto linkedFolder = dir.file ("Linked.vibe").getChildFile ("audio");
    const auto viaLinkedFolder = linkedFolder.getChildFile ("recording_7.wav"); // Linked.vibe/audio -> Other/audio
    const auto deepStaging =
        nested.folder.getChildFile ("vibe-unsaved-x").getChildFile ("audio").getChildFile ("recording_8.wav");

    const auto track = leaveEntryWithTakes (testEngine.engine(), stateDir, folder,
                                            {{"", pathOf (own)},
                                             {"", pathOf (staged)},
                                             {"", pathOf (foreign)},
                                             {"", traversal},
                                             {"", pathOf (linkFile)},
                                             {"", pathOf (viaLinkedFolder)},
                                             {"", pathOf (deepStaging)}});
    for (const auto& file : {own, staged, foreign, linkTarget, deepStaging})
    {
        REQUIRE (file.getParentDirectory().createDirectory().wasOk());
        REQUIRE (vibe::test::writeSineWav (file, 0.5));
    }
    REQUIRE (vibe::test::writeSineWav (audio.getChildFile ("recording_4.wav"), 0.5)); // the traversal's target
    REQUIRE (vibe::test::writeSineWav (other.getChildFile ("recording_7.wav"), 0.5));
    std::error_code error;
    std::filesystem::create_symlink (linkTarget.getFullPathName().toStdString(),
                                     linkFile.getFullPathName().toStdString(), error);
    REQUIRE_FALSE (error);
    REQUIRE (linkedFolder.getParentDirectory().createDirectory().wasOk());
    std::filesystem::create_directory_symlink (other.getFullPathName().toStdString(),
                                               linkedFolder.getFullPathName().toStdString(), error);
    REQUIRE_FALSE (error);

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto entry = onlyEntry (dispatcher);
    INFO (entry.dump());
    REQUIRE (entry.contains ("partialRecordings"));
    CHECK (entry.at ("partialRecordings").size() == 2);
    for (const auto& take : entry.at ("partialRecordings"))
        CHECK (take.at ("trackId") == track);

    // Discard deletes the two accepted files only.
    call (dispatcher, "recovery.discard", {{"id", entry.at ("id")}});
    CHECK_FALSE (own.existsAsFile());
    CHECK_FALSE (staged.existsAsFile());
    CHECK (foreign.existsAsFile());
    CHECK (audio.getChildFile ("recording_4.wav").existsAsFile());
    CHECK (linkTarget.existsAsFile());
    CHECK (linkFile.isSymbolicLink());
    CHECK (other.getChildFile ("recording_7.wav").existsAsFile());
    CHECK (deepStaging.existsAsFile());
}

TEST_CASE ("T-108 review 1 partial takes that cannot be recovered are reported and kept in the restored session",
           "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");
    const auto audio = folder.getChildFile ("audio");
    const auto good = audio.getChildFile ("recording_1.wav");
    const auto unreadable = audio.getChildFile ("recording_2.wav");
    const auto trackless = audio.getChildFile ("recording_3.wav");
    leaveEntryWithTakes (testEngine.engine(), stateDir, folder,
                         {{"", pathOf (good)}, {"", pathOf (unreadable)}, {"gone", pathOf (trackless)}});
    REQUIRE (vibe::test::writeSineWav (good, 0.5));
    writeGarbage (unreadable);
    REQUIRE (vibe::test::writeSineWav (trackless, 0.25));

    std::string id;
    {
        Session restarted (testEngine.engine(), stateDir);
        auto& dispatcher = *restarted;
        const auto entry = onlyEntry (dispatcher);
        INFO (entry.dump());
        id = entry.at ("id").get<std::string>();
        const auto& takes = entry.at ("partialRecordings");
        REQUIRE (takes.size() == 3);
        CHECK (takes[0].at ("lengthSeconds") == 0.5);
        CHECK_FALSE (takes[1].contains ("lengthSeconds")); // unreadable: no "(0.0 s)"
        CHECK (takes[2].at ("lengthSeconds") == 0.25);

        const auto restored = call (dispatcher, "recovery.restore", {{"id", id}});
        INFO (restored.dump());
        REQUIRE (restored.contains ("unrecoveredRecordings"));
        const auto& lost = restored.at ("unrecoveredRecordings");
        REQUIRE (lost.size() == 2);
        CHECK (lost[0].at ("trackName") == "Voice");
        CHECK (lost[0].at ("start") == 2.0);
        CHECK (lost[0].at ("problem").get<std::string>().find ("no WAV file") != std::string::npos);
        CHECK (lost[1].at ("trackId") == "gone");
        CHECK (lost[1].at ("problem").get<std::string>().find ("track") != std::string::npos);
        CHECK (restored.at ("project").at ("tracks").at (0).at ("clips").size() == 1); // the good take

        // The copy written right after restore keeps the two in takes.json; their files stay where they are.
        const auto takesFile =
            recoveryRoot (stateDir).getChildFile (id).getChildFile (vibe::recovery::recoveryFiles::takesFileName);
        REQUIRE (takesFile.existsAsFile());
        const auto kept = json::parse (takesFile.loadFileAsString().toStdString()).at ("takes");
        REQUIRE (kept.size() == 2);
        CHECK (kept[0].at ("file") == pathOf (unreadable));
        CHECK (kept[1].at ("file") == pathOf (trackless));
        CHECK (unreadable.existsAsFile());
        CHECK (trackless.existsAsFile());
        CHECK_FALSE (good.existsAsFile()); // moved into the store
    } // the engine stops before the project is saved

    // Offered again with the session's entry, and Discard cleans them up.
    Session again (testEngine.engine(), stateDir);
    auto& dispatcher = *again;
    const auto entry = onlyEntry (dispatcher);
    INFO (entry.dump());
    CHECK (entry.at ("id") == id);
    REQUIRE (entry.contains ("partialRecordings"));
    CHECK (entry.at ("partialRecordings").size() == 2);
    call (dispatcher, "recovery.discard", {{"id", id}});
    CHECK_FALSE (unreadable.existsAsFile());
    CHECK_FALSE (trackless.existsAsFile());
}

TEST_CASE ("T-108 review 1 with autosave off a restore drops only the recovered takes from takes.json", "[autosave]")
{
    vibe::test::TestEngine testEngine;
    vibe::test::TempDir dir;
    vibe::test::TempDir stateDir;
    const auto folder = dir.file ("Song.vibe");
    const auto audio = folder.getChildFile ("audio");
    const auto good = audio.getChildFile ("recording_1.wav");
    const auto unreadable = audio.getChildFile ("recording_2.wav");
    leaveEntryWithTakes (testEngine.engine(), stateDir, folder, {{"", pathOf (good)}, {"", pathOf (unreadable)}});
    REQUIRE (vibe::test::writeSineWav (good, 0.5));
    writeGarbage (unreadable);

    Session restarted (testEngine.engine(), stateDir);
    auto& dispatcher = *restarted;
    const auto id = onlyEntry (dispatcher).at ("id").get<std::string>();
    call (dispatcher, "settings.set", {{"autosave", {{"enabled", false}}}});
    const auto restored = call (dispatcher, "recovery.restore", {{"id", id}});
    REQUIRE (restored.at ("unrecoveredRecordings").size() == 1);
    const auto takesFile =
        recoveryRoot (stateDir).getChildFile (id).getChildFile (vibe::recovery::recoveryFiles::takesFileName);
    REQUIRE (takesFile.existsAsFile());
    const auto kept = json::parse (takesFile.loadFileAsString().toStdString()).at ("takes");
    REQUIRE (kept.size() == 1);
    CHECK (kept[0].at ("file") == pathOf (unreadable));
}
