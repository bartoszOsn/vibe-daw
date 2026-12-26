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
    disk, then rename); `recovery.json` is written after the copy, so an entry without it does not count. If the copy
    needs a higher format version than the existing `recovery.json` has (T-138, ADR T-137-6), that file gets the number
    before the copy, so a crash never leaves layers under a 1. When the copy moves (the first copy after restoring a
    `projectFileNewer` entry goes to the entry folder) the previous copy is deleted only after both, so a crash at any
    point leaves a complete entry; the number then does not fall before the next autosave. The same goes for a copy
    that a crash before that deletion left in the entry folder of a session whose copy is in the project folder.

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

    Partial recordings (T-108): when an audio take starts (and when a track is punched in), takesChanged() writes a
    copy at once (the project as it is at the take start, so the recorded tracks are in it, also for a project
    without unsaved changes) and `takes.json` in the entry folder (after recovery.json) with each take's track,
    start and the absolute path of the WAV file Tracktion records into (`<audio root>/audio/recording_<n>.wav`;
    for a never-saved project that is its staging folder in the system temp folder, which the system may clean up).
    While a take runs, the session is kept even if the project has no unsaved changes. After the take ended, the next
    tick() writes a copy at once (the take is in it) and the next written copy drops takes.json. A crashed session's
    entry lists its partial takes whose files still exist (RecoveryEntry::partialTakes); load() repairs each file
    (finishes its WAV header), stores it and adds it as a take clip at its start, and recovery.restore then writes a
    copy right after it (restoredWithTakes), so the recovered takes are never only in memory. A take load() cannot
    turn into a clip (no readable WAV header yet, more than 4 GB, its track missing) is reported (recovery.restore's
    unrecoveredRecordings) and stays in the adopted session's takes.json (its file stays where it is), so it is
    offered again, and can be discarded, if this session stops before the project is saved. discard() deletes the
    partial files with the entry. Clean-up never deletes a partial file: only the user's decision (restore or
    discard) does. A takes.json path is accepted only for a file named like a recording in progress, directly in the
    entry's project `audio/` folder or in the `audio/` folder of a `vibe-unsaved-*` staging folder in
    vibe::temporaryDirectory() (a never-saved project, or one saved during the take), after resolving symbolic links
    and `..` (a symbolic link itself is refused), so a stale or edited takes.json can never make recovery move or
    delete another file. MIDI takes in progress are not on disk and are not recovered. With autosave off nothing is
    recorded.
    Known cost: the take-start copy is written synchronously on the message thread (for a never-saved project's first
    copy that includes copying its audio store), so the UI may stall briefly when a take starts; the recording
    thread is not affected.

    Threading: message thread only.
*/
namespace recoveryFiles
{
/** Folder of the recovery entries inside the engine's state folder. */
inline constexpr const char* rootFolderName = "Recovery";
/** Folder of the recovery copies inside a project folder. */
inline constexpr const char* projectFolderName = "recovery";
inline constexpr const char* entryFileName = "recovery.json";
/** T-108: the takes in progress of a session, next to recovery.json. */
inline constexpr const char* takesFileName = "takes.json";
inline constexpr const char* takesFormatName = "vibe-recovery-takes";
inline constexpr const char* editFileName = "project.tracktionedit";
inline constexpr const char* editFileExtension = ".tracktionedit";
/** Engine settings file inside the engine's state folder. */
inline constexpr const char* settingsFileName = "vibe-settings.json";
inline constexpr const char* formatName = "vibe-recovery";
/** Of takes.json. recovery.json has the version of its copy (model::formatVersionFor). */
inline constexpr int takesFormatVersion = 1;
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

/** T-108: an audio take that was being recorded when the engine stopped (schema PartialRecording plus its file). */
struct PartialTake
{
    std::string trackId;
    std::string trackName;
    double startSeconds = 0.0;
    double startBeat = 0.0;
    juce::File file;
    /** Of the audio on disk (listing); nothing if the file is no WAV file that can be read (e.g. the engine died
        before the writer's first flush). */
    std::optional<double> lengthSeconds;
};

/** T-108: a partial take load() could not turn into a take clip (its file stays where it is). */
struct UnrecoveredTake
{
    PartialTake take;
    std::string problem;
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
    /** T-108: partial recordings of the session whose files exist. */
    std::vector<PartialTake> partialTakes;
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

    /** T-108: the open project's recorder reports a change of its audio takes in progress (model::Recorder::
        audioTakesInProgress): a take started or a track was punched in (a copy and takes.json are written now, see
        the class comment), or the take ended (the next tick() writes a copy). Call between commands only. */
    /** Returns true if it wrote a copy (the copy's flush reverts its own undo transaction). */
    bool takesChanged (model::Project* project, std::uint64_t generation);

    /** T-108: recovery.restore restored the open project from an entry with partial takes, now adopted: the next
        tick() writes a copy at once (it holds the recovered takes) and drops takes.json (its files are in the store
        now), except the takes in `unrecovered` (load() could not recover them): they stay in takes.json. Call
        inside the command; the dispatcher runs tick() right after it (copyDueNow). */
    void restoredWithTakes (const std::vector<UnrecoveredTake>& unrecovered);

    /** T-108: a copy is due at once (a take ended, or partial takes were restored): the dispatcher runs tick()
        right after the command. */
    [[nodiscard]] bool copyDueNow() const noexcept { return copyDue; }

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

    /** Loads `entry` as a new Project (see the class comment): dirty, unversioned, empty undo history; its partial
        takes become take clips; the ones that cannot are added to `unrecovered` (if given). */
    [[nodiscard]] std::variant<std::unique_ptr<model::Project>, model::ProjectFileFailure>
    load (tracktion::Engine& engine, const RecoveryEntry& entry,
          std::vector<UnrecoveredTake>* unrecovered = nullptr) const;

    /** Makes `entry` the session of the project with `generation` (after recovery.restore replaced the project);
        for a saved project restored into its folder its recorded hash becomes the base of later copies. False if its
        lock cannot be taken (another engine took it). */
    bool adopt (const RecoveryEntry& entry, std::uint64_t generation);

    /** Deletes the entry's files, its partial recordings (T-108) and its lock file. False if they could not all be
        deleted. */
    bool discard (const RecoveryEntry& entry) const;

    /** The current session's id (tests). */
    [[nodiscard]] std::optional<std::string> sessionId() const;

    [[nodiscard]] juce::File recoveryRoot() const;

    /** Steps of writing a copy after which a crash is simulated (tests). */
    enum class WriteStep
    {
        versionRaised, ///< recovery.json got the higher format version of the copy that comes next (not always a step)
        copyWritten,   ///< the new copy is on disk, recovery.json is not updated yet
        entryWritten,  ///< recovery.json points at the new copy, a previous copy elsewhere is not deleted yet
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
    /** T-108: the open project's audio takes in progress (written to takes.json with every copy). */
    std::vector<PartialTake> liveTakes;
    /** T-108: partial takes of the restored entry that could not be recovered: kept in takes.json (restoredWithTakes).
     */
    std::vector<PartialTake> keptTakes;
    /** T-108: a take ended (or partial takes were restored) since the last copy: the next tick() writes one at
        once. */
    bool copyDue = false;
};

/** The folder for Recovery/ when the engine's settings are in `prefsFolder`: `prefsFolder` itself, except on Windows
    when `prefsFolder` is the platform default (`customSettingsFolder` false), where it is
    %LOCALAPPDATA%/<prefsFolder name> (the LOCALAPPDATA environment variable, else the local application data
    folder): recovery copies with audio do not belong in a roaming profile. */
[[nodiscard]] juce::File defaultRecoveryParent (const juce::File& prefsFolder, bool customSettingsFolder);

/** True if `id` has the form of a recovery id (32 lowercase hex digits). */
[[nodiscard]] bool isRecoveryId (std::string_view id);
} // namespace vibe::recovery
