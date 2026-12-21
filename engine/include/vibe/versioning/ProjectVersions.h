#pragma once

#include "vibe/model/Project.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace vibe::versioning
{
/**
    Project versions (ARCHITECTURE §6, T-079): named snapshots of the whole project state, stored in the project
    folder:

    - `versions/<id>/project.tracktionedit`: the Edit state XML at the time of the version (as project.save
      writes it).
    - `versions/<id>/version.json`: metadata (format, formatVersion, id, name, note, timestamp, parent, auto).
    - `versions/head.json`: `{"current": id, "projectFileIsCurrent": bool, "projectFileSha256": hex}`: which
      version the project file is based on and whether it holds exactly that version's state. The claim
      `projectFileIsCurrent` is trusted on open only if `projectFileSha256` matches the SHA-256 of the project
      file's bytes, so a head left stale by a crash, a failed head write, an older build or an external edit
      never hides unversioned changes.

    Ids are `v1`, `v2`, ... (one more than the highest id in the folder, at most `v999999999`; beyond that
    version.save fails with ioError). A version folder counts only once its `version.json` is written (last,
    atomically), so an interrupted save leaves no listed version. Audio is never copied: the snapshot's clips
    reference `audio/<hash>.<ext>` relative to the project folder like the project file does (the
    content-addressed store, ADR-037, never deletes files).

    `head.json` describes the project file. project.save invalidates it (projectFileIsCurrent: false) before the
    project file is replaced and writes the final head afterwards; version.save writes it when the saved state
    equals the project file. project.open reads it to restore the model::VersionLinks and whether the opened
    state is already stored in a version (missing, stale or unreadable = not known to be).

    Threading: message thread only.
*/
namespace versionFiles
{
inline constexpr const char* editFileName = "project.tracktionedit";
inline constexpr const char* metadataFileName = "version.json";
inline constexpr const char* headFileName = "head.json";
/** Largest version number: ids have at most 9 digits. */
inline constexpr std::uint32_t maxVersionNumber = 999'999'999;
inline constexpr const char* formatName = "vibe-version";
inline constexpr int formatVersion = 1;
/** Longest version name / note accepted by saveVersion (characters). */
inline constexpr int maxNameLength = 128;
inline constexpr int maxNoteLength = 4000;
} // namespace versionFiles

/** Metadata of one version (schema ProjectVersion). */
struct VersionInfo
{
    std::string id;
    std::string name;
    std::optional<std::string> note;
    std::string timestamp;
    std::optional<std::string> parent;
    bool automatic = false;
};

enum class VersionError
{
    noPath,          ///< the project has never been saved (no folder to store versions in)
    invalidName,     ///< empty or too long name, too long note
    versionNotFound, ///< no version with that id
    invalidVersion,  ///< the version's files cannot be read as a project
    ioError,         ///< writing the version failed
};

struct VersionFailure
{
    VersionError error = VersionError::ioError;
    std::string message;
    /** File system path the failure is about, or the offending parameter name for invalidName. */
    std::string path;
};

/** The `versions/` folder of a project folder. */
[[nodiscard]] juce::File versionsFolder (const juce::File& projectFolder);

/** All complete versions in `projectFolder`, oldest (lowest id) first. Unreadable entries are skipped. */
[[nodiscard]] std::vector<VersionInfo> listVersions (const juce::File& projectFolder);

/** Stores the project's current state as a new version (automatic = kept by a switch). On success the version
    becomes the project's current one (VersionLinks::current, savePoint().markVersioned()) and, if an A/B slot is
    active (T-080), that slot's version; if the project has no
    unsaved changes the project file holds this state too, which is recorded in head.json. `liveChangesOpen`: live
    gestures are open (T-101), so the state is no undo step's state and stays "unversioned".
    Does not touch the undo history. */
[[nodiscard]] std::variant<VersionInfo, VersionFailure> saveVersion (model::Project& project, const std::string& name,
                                                                     const std::optional<std::string>& note,
                                                                     bool automatic, bool liveChangesOpen);

/** Loads version `id` of `project` (which must have a folder) as a new Project: empty undo history, same folder,
    VersionLinks::current = id, state counted as versioned; clean only if the project file holds the same version
    (VersionLinks::projectFile, taken over from `project`), otherwise dirty; no A/B pair (the caller carries it
    over, T-080). `project` is not changed. */
[[nodiscard]] std::variant<std::unique_ptr<model::Project>, VersionFailure>
loadVersion (tracktion::Engine& engine, model::Project& project, std::string_view id);

/** T-081: loads version `id` of the project in `projectFolder` (must not be empty) as a separate Project, only to
    read its state (version.diff): no version links, nothing else changes. Fails with versionNotFound or
    invalidVersion like loadVersion. */
[[nodiscard]] std::variant<std::unique_ptr<model::Project>, VersionFailure>
loadVersionForReading (tracktion::Engine& engine, const juce::File& projectFolder, std::string_view id);

/** True if `id` names a complete version of `projectFolder`. */
[[nodiscard]] bool versionExists (const juce::File& projectFolder, std::string_view id);

/** Before project.save replaces the project file in `folder`: if `folder` is the project's own folder, marks
    head.json as not describing the project file (keeps `current`; removes the head if there is no current
    version). Another folder is left alone. Best effort: if it fails, the hash in head.json still exposes the
    changed file on open. Returns a failure message, or nothing. */
[[nodiscard]] std::optional<VersionFailure> projectFileSaving (model::Project& project, const juce::File& folder);

/** After project.save wrote the project file into project.folder(): `folderChanged` (save as, first save) drops the
    links to versions of another folder; then head.json is written (or removed when there is nothing to record).
    Returns a failure message, or nothing. The project file is saved either way; on failure head.json stays as
    projectFileSaving left it, so a reopened project counts as unversioned (conservative). */
[[nodiscard]] std::optional<VersionFailure> projectFileSaved (model::Project& project, bool folderChanged);

/** After project.open: restores VersionLinks and the "versioned" mark from head.json (see above; the mark only if
    the head's projectFileSha256 matches the project file). */
void projectFileOpened (model::Project& project);
} // namespace vibe::versioning
