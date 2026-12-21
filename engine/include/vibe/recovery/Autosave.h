#pragma once

#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace vibe::recovery
{
/**
    Autosave and crash recovery (T-086, PRD §8, ADR-034).

    While the open project has unsaved changes (`dirty`), the engine writes a recovery copy of it (the Edit XML from
    model::flushedEditXml, so the live tree and the undo history stay as they are):

    | Project     | Recovery copy                                         |
    |-------------|-------------------------------------------------------|
    | saved       | `<project>.vibe/recovery/<id>.tracktionedit`          |
    | never saved | `<recovery>/Recovery/<id>/project.tracktionedit`, `audio/` |

    The entry (index) of both is `<recovery>/Recovery/<id>/recovery.json`.

    `<state>` is the engine's settings folder (tracktion::PropertyStorage::getAppPrefsFolder(), e.g.
    ~/.config/VibeDAW on Linux, or --settings-dir) and holds the settings file. `<recovery>` is the same folder, except
    on Windows without --settings-dir, where it is the local (not roaming) application data folder
    (%LOCALAPPDATA%/VibeDAW, defaultRecoveryParent): copies of never-saved projects carry their audio and must not be
    synced with a roaming profile. The user's project file (`project.tracktionedit`, the manifest, `versions/` and
    `versions/head.json`) is never written by autosave. Each file is written atomically (temporary file, flushed to
    disk, then rename); `recovery.json` is written after the copy, so an entry without it does not count; when the copy
   moves (the first copy after restoring a `projectFileNewer` entry goes to the entry folder) the previous copy is
   deleted only after both, so a crash at any point leaves a complete entry.

    An autosave session belongs to one open project (one Project instance): `<id>` is a fresh UUID, and the session
    holds a juce::InterProcessLock named after it while the engine runs, so recovery.list never offers the work of an
    engine that is still running (a crash or kill releases the lock). The lock file JUCE creates for it on POSIX is
    deleted when the session ends (the lock is held before the entry folder exists and released after it is gone).
    The session's files are removed when the project becomes clean (project.save, or undo back to the saved state),
    when autosave is turned off (settings.set enabled: false) and when the project is replaced (project.new/open,
    version.switch, recovery.restore: those keep the old state elsewhere or discard it on purpose). A clean engine
    shutdown (destruction of the CommandDispatcher) first writes a final copy if the project has changes the last
    copy does not hold, so the work offered at the next start is the session's last state.

    Staleness: the entry of a saved project records the SHA-256 of the project file its state is based on: the hash
    taken when this engine read or wrote that file (project.open, project.save, or the entry recovery.restore adopted;
    projectFileRead / projectSaved / adopt), kept for as long as the project stays bound to that folder (version.switch
    keeps it: it never writes the project file). Without a known base (e.g. the file could not be read) no hash is
    recorded, which counts as stale. If the project file differs when the entry is listed (it was saved later, by
    this or any other engine, also while this session was still running), the entry is listed with
    `projectFileNewer` and recovery.restore opens the copy as a never-saved project (no folder), so a later
    project.save can never overwrite the newer file; it needs a path (Save As). Saving a project never deletes other
    sessions' entries for its folder: work the user deferred ("Later") stays offered, as `projectFileNewer`.

    Restoring a `projectFileNewer` entry copies only the store files (`audio/<sha256>.<ext>`) that the recovered
    Edit references (clips and sampler sounds) from the project folder into the new project's staging folder (the
    undo history starts empty, so nothing else can come back), and hard-links them into the entry folder's audio/
    where possible, so the first autosave of the restored (now never-saved) project finds them there and copies
    nothing. Remaining cost: the referenced audio is copied once, synchronously on the message thread, and needs
    that much free space in the temp folder; where a hard link is impossible (staging and Recovery/ on different
    file systems, e.g. a tmpfs /tmp), the first autosave copies it once more into Recovery/<id>/audio.

    Clean-up (cleanUp(), run by enable() at engine start; projectSaved() does the project-folder part for the saved
    folder): entries of dead sessions that can never be offered are deleted: an entry folder without a readable
    recovery.json (crash during its first write), and an entry whose recovery copy is gone while its project folder
    still exists. An entry whose project folder is missing (moved, deleted, unmounted drive) is kept for
    abandonedAfterDays, then deleted. In a project's recovery/ folder, leftover temporary files of unlocked sessions
    are deleted, and copies without an entry in this state folder (e.g. of an engine with another --settings-dir)
    after abandonedAfterDays. Entries of a newer format are never deleted. list() (recovery.list) deletes nothing.

    When: a copy is due when the oldest change it does not hold yet is `intervalSeconds` old (default 120 s), or after
    `afterCommands` successful changing commands since the last copy (default 25); never while a live control gesture
    is open (it is retried on the next tick after the gesture ends). The CommandDispatcher reports commands
    (noteCommand) and runs tick() from a 1 s message-thread timer between commands only.

    Recovery (recovery.restore): the copy is loaded like project.open; a saved project belongs to its folder again
    (relative audio paths resolve there) unless `projectFileNewer`, a never-saved one gets its audio copied into the
    new project's staging folder. The restored project is dirty and unversioned (model::SavePoint::markUnsaved/
    markUnversioned; ADR-089), and the entry becomes the new project's session, so its files stay until the project
    is saved or discarded. recovery.restore refuses to replace an open project with unsaved changes unless the caller
    passes discardCurrent (the UI asks Save / Discard / Cancel first, like New and Open).

    Locks (InterProcessLock): POSIX record locks belong to the process, so probing the lock of a session held by this
    process would release it. A manager never probes its own session; do not enable two managers on the same state
    folder in one process.
    Known race (accepted): the POSIX lock file is unlinked right after the lock is released (releaseLock). Another
    engine that opens the same path in that gap and locks it holds a lock on the unlinked inode; a third engine then
    creates a new file at the path, locks that, and wrongly sees the session as dead. This needs three engines on
    one state folder within microseconds; detecting it (re-checking the inode after locking) is not possible through
    juce::InterProcessLock.

    Threading: message thread only.
*/
namespace recoveryFiles
{
/** Folder of the recovery entries inside the engine's state folder. */
inline constexpr const char* rootFolderName = "Recovery";
/** Folder of the recovery copies inside a project folder. */
inline constexpr const char* projectFolderName = "recovery";
inline constexpr const char* entryFileName = "recovery.json";
inline constexpr const char* editFileName = "project.tracktionedit";
inline constexpr const char* editFileExtension = ".tracktionedit";
/** Engine settings file inside the engine's state folder. */
inline constexpr const char* settingsFileName = "vibe-settings.json";
inline constexpr const char* formatName = "vibe-recovery";
inline constexpr int formatVersion = 1;
} // namespace recoveryFiles

inline constexpr int defaultIntervalSeconds = 120;
/** Entries whose project folder is missing, and orphaned copies in a project's recovery/ folder, are deleted after
    this many days. */
inline constexpr int abandonedAfterDays = 30;
inline constexpr int defaultAfterCommands = 25;

/** schema AutosaveSettings. */
struct AutosaveSettings
{
    bool enabled = true;
    int intervalSeconds = defaultIntervalSeconds;
    int afterCommands = defaultAfterCommands;

    bool operator== (const AutosaveSettings&) const = default;
};

/** Recoverable work (schema RecoveryEntry plus its files). */
struct RecoveryEntry
{
    std::string id;
    std::string savedAt;
    std::string name;
    /** The project folder of a saved project; nothing for a never-saved one. */
    std::optional<juce::File> projectFolder;
    int trackCount = 0;
    /** The project file was saved (changed) after this copy was made, or its state at that time is unknown: the copy
        is restored without its folder (see the class comment). Always false for a never-saved project. */
    bool projectFileNewer = false;
    /** The recorded SHA-256 of the project file the copy is based on (saved projects; nothing if unknown). */
    std::optional<std::string> projectFileSha256;
    /** `<recovery>/Recovery/<id>` */
    juce::File entryFolder;
    /** The recovery copy of the Edit. */
    juce::File editFile;
};

/** What one tick() did. */
enum class AutosaveOutcome
{
    idle,              ///< nothing due (or autosave off / not enabled / no project)
    written,           ///< a recovery copy was written
    removed,           ///< the project is clean: the session's files were removed
    waitingForGesture, ///< a copy is due but a live gesture is open
    failed,            ///< writing failed (logged); retried after another interval
};

class AutosaveManager final
{
public:
    using Clock = std::chrono::steady_clock;

    AutosaveManager();
    /** Releases the session lock (and deletes its lock file); keeps the files (a clean shutdown with unsaved work
        leaves it recoverable; see shutdown()). */
    ~AutosaveManager();

    AutosaveManager (const AutosaveManager&) = delete;
    AutosaveManager& operator= (const AutosaveManager&) = delete;

    /** Turns autosave on with `stateFolder` as the engine's state folder (settings file) and `recoveryParent` as the
        folder of Recovery/ (`stateFolder` if not given; see defaultRecoveryParent). Loads the stored settings
        (defaults if missing or unreadable). Until this is called nothing is ever written. */
    void enable (const juce::File& stateFolder, const juce::File& recoveryParent = {});
    [[nodiscard]] bool isEnabled() const noexcept { return stateFolder != juce::File{}; }

    [[nodiscard]] const AutosaveSettings& settings() const noexcept { return currentSettings; }
    /** Stores and applies new settings; returns an error message (nothing changed) if they cannot be stored. Without
        enable() the settings live in memory only. Turning autosave off removes the current session's files. */
    [[nodiscard]] std::optional<std::string> applySettings (const AutosaveSettings& newSettings);

    /** A changing command succeeded. `project`/`generation`: the open project after it (generation counts project
        replacements). Removes the session's files at once if the project is clean (e.g. after project.save). */
    void noteCommand (model::Project* project, std::uint64_t generation, Clock::time_point now);

    /** Writes a recovery copy if one is due (see the class comment). Call between commands only. */
    AutosaveOutcome tick (model::Project* project, std::uint64_t generation, bool gesturesOpen, Clock::time_point now);

    /** The engine shuts down cleanly with `project` open: writes a final copy if it has changes the last copy does
        not hold (autosave on). Call between commands only. */
    void shutdown (model::Project* project, std::uint64_t generation);

    /** project.open read the project file in `folder`: records its hash as the base of later copies (see the class
        comment). */
    void projectFileRead (const juce::File& folder);

    /** project.save wrote the project file in `folder`: records its hash as the base of later copies and deletes
        garbage (temporary files, old orphans) in its recovery/ folder. Never deletes other sessions' entries. */
    void projectSaved (const juce::File& folder);

    /** Deletes dead sessions' files that can never be offered (see the class comment). enable() runs it. */
    void cleanUp() const;

    /** Recoverable entries, newest first: complete entries whose session is not held by a running engine. Deletes
        nothing (cleanUp() does). */
    [[nodiscard]] std::vector<RecoveryEntry> list() const;
    /** The listed entry with this id, or nothing (unknown, malformed, held by a running engine or this one). */
    [[nodiscard]] std::optional<RecoveryEntry> find (std::string_view id) const;

    /** Loads `entry` as a new Project (see the class comment): dirty, unversioned, empty undo history. */
    [[nodiscard]] std::variant<std::unique_ptr<model::Project>, model::ProjectFileFailure>
    load (tracktion::Engine& engine, const RecoveryEntry& entry) const;

    /** Makes `entry` the session of the project with `generation` (after recovery.restore replaced the project);
        for a saved project restored into its folder its recorded hash becomes the base of later copies. False if its
        lock cannot be taken (another engine took it). */
    bool adopt (const RecoveryEntry& entry, std::uint64_t generation);

    /** Deletes the entry's files (and its lock file). False if they could not all be deleted. */
    bool discard (const RecoveryEntry& entry) const;

    /** The current session's id (tests). */
    [[nodiscard]] std::optional<std::string> sessionId() const;

    [[nodiscard]] juce::File recoveryRoot() const;

    /** Steps of writing a copy after which a crash is simulated (tests). */
    enum class WriteStep
    {
        copyWritten,  ///< the new copy is on disk, recovery.json is not updated yet
        entryWritten, ///< recovery.json points at the new copy, a previous copy elsewhere is not deleted yet
    };
    /** Tests only: called at each WriteStep of a copy write; returning true stops the write there, as if the process
        died at that point (nothing after it happens, also on later writes while it keeps returning true). */
    std::function<bool (WriteStep)> crashPointForTests;

private:
    struct Session;

    void startOver (std::uint64_t generation);
    void removeSession();
    [[nodiscard]] std::optional<std::string> write (model::Project& project, std::uint64_t generation);
    struct Inspected
    {
        std::optional<RecoveryEntry> entry; ///< a complete, offerable entry
        bool garbage = false;               ///< a dead entry that can never be offered: delete it
    };
    /** Call with the entry's lock held. Reads only. */
    [[nodiscard]] Inspected inspectEntry (const juce::File& entryFolder) const;
    void cleanUpProjectCopies (const juce::File& projectFolder) const;

    juce::File stateFolder;
    juce::File recoveryParent;
    AutosaveSettings currentSettings;
    std::unique_ptr<Session> session;
    /** The project file this engine last read or wrote, and its hash then (staleness, see the class comment). */
    struct ProjectFileBase
    {
        juce::File folder;
        std::optional<std::string> sha256;
    };
    ProjectFileBase projectFileBase;
    std::uint64_t knownGeneration = 0;
    std::optional<Clock::time_point> pendingSince;
    int commandsSinceCopy = 0;
};

/** The folder for Recovery/ when the engine's settings are in `prefsFolder`: `prefsFolder` itself, except on Windows
    when `prefsFolder` is the platform default (`customSettingsFolder` false), where it is
    %LOCALAPPDATA%/<prefsFolder name> (the LOCALAPPDATA environment variable, else the local application data
    folder): recovery copies with audio do not belong in a roaming profile. */
[[nodiscard]] juce::File defaultRecoveryParent (const juce::File& prefsFolder, bool customSettingsFolder);

/** True if `id` has the form of a recovery id (32 lowercase hex digits). */
[[nodiscard]] bool isRecoveryId (std::string_view id);
} // namespace vibe::recovery
