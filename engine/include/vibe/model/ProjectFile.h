#pragma once

#include "vibe/model/Project.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace vibe::model
{
/**
    On-disk project format (T-008): a project folder `<name>.vibe/` containing

    | Entry                   | Contents                                                          |
    |-------------------------|-------------------------------------------------------------------|
    | `project.tracktionedit` | The tracktion::Edit state as XML                                  |
    | `vibe.json`             | Manifest: `{"format": "vibe-project", "formatVersion", "appVersion"}` |
    | `audio/`                | Audio files used by the project (relative paths resolve here)     |

    `versions/` holds the project versions (T-079, vibe/versioning/ProjectVersions.h). Each file is written atomically
    (temporary file in the same folder, then rename), so a failed save never leaves a half-written file.

    Threading: message thread only.
*/
namespace projectFiles
{
inline constexpr const char* folderExtension = ".vibe";
inline constexpr const char* editFileName = "project.tracktionedit";
inline constexpr const char* manifestFileName = "vibe.json";
inline constexpr const char* audioFolderName = "audio";
/** Project versions (ARCHITECTURE §6, T-079). */
inline constexpr const char* versionsFolderName = "versions";
inline constexpr const char* formatName = "vibe-project";
/** Newest format version this build writes and reads (formatVersionFor()); opening a newer one fails with
    invalidProject. */
inline constexpr int newestFormatVersion = 2;
} // namespace projectFiles

/** ADR T-137-6: the format version of a file with this Edit state: 2 if a track has a rack or layers (T-138), else 1.
    Older versions would open layers as loose tracks and lose the rack, so they must refuse a 2. The number that every
    file with or about an Edit state carries: vibe.json, version.json, recovery.json. */
[[nodiscard]] int formatVersionFor (const juce::XmlElement& editXml);

/** Why a project folder could not be saved or opened. */
enum class ProjectFileError
{
    invalidPath,    ///< not an absolute path ending in .vibe, or not usable as a project folder for saving
    notFound,       ///< the project folder does not exist
    invalidProject, ///< the folder is not a readable Vibe project (missing/corrupt manifest or Edit, newer format)
    ioError,        ///< reading or writing the file system failed
};

struct ProjectFileFailure
{
    ProjectFileError error = ProjectFileError::ioError;
    std::string message;
    /** File system path the failure is about (may be empty for invalidPath). */
    std::string path;
};

/** Path syntax rules for absolutePathProblem(). */
enum class PathRules
{
    posix,   ///< must start with `/`; `~` and `~user` are rejected (not expanded)
    windows, ///< must be `X:\...` / `X:/...` or a UNC path `\\server\...`; drive-relative `C:x` and
             ///< root-relative `\x` / `/x` are rejected, as is a leading `~`
    native,  ///< the rules of the platform this build runs on
};

/** Returns why `path` is not an absolute path under `rules`, or nothing if it is. Pure string check (no
    file system access), so both platforms' rules can be unit-tested anywhere. */
[[nodiscard]] std::optional<std::string> absolutePathProblem (std::string_view path,
                                                              PathRules rules = PathRules::native);

/** Parses a project folder path: must be non-empty, absolute (absolutePathProblem) and end in `.vibe`
    (case-insensitive) with a non-empty name. Relative paths are rejected (there is no meaningful working
    directory for clients). */
[[nodiscard]] std::variant<juce::File, ProjectFileFailure> projectFolderFromPath (std::string_view path);

/** Saves `project` into `folder` (see projectFolderFromPath) and on success makes it the project's folder.
    Creates the folder (and parents) if missing. An existing folder is used only if it is
    - the project's own current folder, or
    - empty (hidden entries count), or
    - an incomplete project folder: nothing but Vibe's own entries (manifest, Edit file, `audio/`, `versions/`,
      save temp files) and not both the manifest and the Edit file - e.g. left by an interrupted first save -
      whose `versions/` folder, if any, is empty (versions of another project are never taken over, T-079).
    Anything else fails with invalidPath: an unrelated folder is never written into, and "save as" over a
    different (complete) Vibe project is refused so its files never mix with this project's.
    The manifest is written before the Edit file, so an interrupted first save stays recognisable as ours.
    When `folder` is not the project's current audio root (save as, or the first save of a never-saved project),
    the imported audio files are copied into `folder/audio/` first (copyAudioStore, AudioFiles.h).
    A crash never leaves layers under a format version 1: only a version that falls is written after the Edit file.
    Does not touch the undo history. `crashAfterWriting` is for tests: called with each file that was written; true
   stops the save there, as if the process died. */
[[nodiscard]] std::variant<std::monostate, ProjectFileFailure>
saveProject (Project& project, const juce::File& folder,
             const std::function<bool (const juce::File&)>& crashAfterWriting = {});

/** Loads the project saved in `folder`. The new project has an empty undo history and folder() == folder.
    The loaded state is validated against the schema (schema::Project ranges, e.g. tempo 20..999 and time
    signature 1..32, for every tempo and time signature change); a violation fails with invalidProject. */
[[nodiscard]] std::variant<std::unique_ptr<Project>, ProjectFileFailure> openProject (tracktion::Engine& engine,
                                                                                      const juce::File& folder);

/** The Edit state XML that saveProject writes: the Edit with current plugin and track state flushed into it. Leaves
    the live tree and the undo history as they were (no undo actions). nullptr only if the Edit cannot be
    serialised. Used for project versions too (T-079). */
[[nodiscard]] std::unique_ptr<juce::XmlElement> flushedEditXml (Project& project);

/** Loads a project from an Edit file written by saveProject (or a version snapshot, T-079) whose relative audio
    paths resolve in the project folder `folder`. Same checks and result as openProject, without the manifest. */
[[nodiscard]] std::variant<std::unique_ptr<Project>, ProjectFileFailure>
loadProjectFromEditFile (tracktion::Engine& engine, const juce::File& editFile, const juce::File& folder);
} // namespace vibe::model
