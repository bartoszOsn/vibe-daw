#pragma once

#include "vibe/model/StretchedAudio.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
/**
    Audio warp (T-132, docs/decisions/T-132.md): a warped audio clip follows the project tempo without changing its
   pitch.

    Model. A warped clip knows the tempo of its file (`sourceBpm`), so its content is measured in beats of the file. The
    clip plays a stretched copy of the whole file, made for the current tempo (StretchedAudioCache), in which one beat
   of the file lasts one beat of the project. Everything else about the clip (offset, loop, fades, all in seconds of
   song time) refers to that copy exactly as an unwarped clip's refers to the file, so the clip commands work alike. At
   a project tempo equal to sourceBpm the file itself is played.

    Until the copy is ready the clip plays the file at another speed: in time with the project, at a shifted pitch.
    Offline renders wait for the copy (WarpedAudioHold).

    Stored in the clip's state as `vibeWarpSourceBpm`; absent = not warped, so older projects are unchanged.

    Like the helpers in Clips.h, mutating functions record their changes in the Edit's UndoManager and do not
    validate their arguments (command handlers do). Message thread only.
*/

/** Range of the source tempo; the same as the project tempo's. */
inline constexpr double minSourceBpm = 20.0;
inline constexpr double maxSourceBpm = 999.0;

/** The tempo of a warped clip's file, or nullopt if the clip is not warped. */
[[nodiscard]] std::optional<double> warpSourceBpm (const tracktion::Clip& clip);

/** The warp as reported by project.get. */
[[nodiscard]] std::optional<schema::ClipWarp> toSchemaWarp (const tracktion::Clip& clip);

/** Song seconds per second of the clip's file at the current tempo: 1 for a clip that is not warped. */
[[nodiscard]] double contentStretch (tracktion::WaveAudioClip& clip);

/** What setClipWarp() would multiply the clip's content by, in beats (1 = nothing moves). */
[[nodiscard]] double warpBeatsFactor (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm);

/** Warps the clip with this source tempo, or stops warping it (nullopt). The clip keeps its start and the part of the
    file it plays, so its length in beats changes by warpBeatsFactor(). A looped clip keeps its length; its loop keeps
    the part of the file that repeats. Fades keep their length. */
void setClipWarp (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm);

/** A warped clip's place and content in beats, taken before a tempo map change. */
struct StoredWarpedClip
{
    tracktion::WaveAudioClip::Ptr clip;
    double clipStart = 0.0;
    double clipEnd = 0.0;
    double offset = 0.0;
    double loopStart = 0.0;
    double loopLength = 0.0; ///< 0 = not looped
    double beatsPerSecond = 0.0;
};
[[nodiscard]] std::vector<StoredWarpedClip> storedWarpedClips (tracktion::Edit& edit);

/** After a tempo map change: gives each warped clip whose tempo changed its old values in beats (recorded in the
    UndoManager, in the tempo change's transaction). */
void restoreWarpedClips (const std::vector<StoredWarpedClip>& clips);

/** Makes sure every warped clip of `edit` has its stretched copy, waiting for it if needed (the message loop runs
    meanwhile), and keeps the copies while the returned object exists. For offline renders of any Edit. */
class WarpedAudioHold final
{
public:
    explicit WarpedAudioHold (tracktion::Edit& edit);
    ~WarpedAudioHold();
    WarpedAudioHold (const WarpedAudioHold&) = delete;
    WarpedAudioHold& operator= (const WarpedAudioHold&) = delete;

    /** Why a copy could not be made; empty if everything is ready. */
    [[nodiscard]] const std::string& error() const noexcept { return problem; }

private:
    std::unique_ptr<StretchedAudioCache::User> user;
    std::string problem;
};

/** Keeps the stretched copies of the open project's warped clips up to date and rebuilds the playback graph when what a
    clip plays has changed. Owned by the Project. */
class WarpSync final : private StretchedAudioCache::User
{
public:
    WarpSync (tracktion::Edit& edit, StretchedAudioCache& cache);

    /** Call after every change of the project (Project::settlePendingChanges()). Records nothing. */
    void update();

    /** True while a warped clip waits for its stretched copy. */
    [[nodiscard]] bool isStretching();

private:
    void stretchedAudioReady() override;
    [[nodiscard]] std::vector<juce::String> playedFiles();
    void keepFilesOpen();

    tracktion::Edit& edit;
    StretchedAudioCache& cache;
    /** The files that warped clips play, by path. Tracktion opens a file up to 20 ms after a graph first reads it and
        plays silence until then; a file that is open already sounds from the first sample. */
    std::map<juce::String, tracktion::AudioFileCache::Reader::Ptr> openFiles;
    std::vector<juce::String> lastPlayed; ///< clip and stretched copy, for each warped clip
};
} // namespace vibe::model
