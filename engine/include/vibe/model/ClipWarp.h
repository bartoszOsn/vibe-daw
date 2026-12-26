#pragma once

#include "vibe/model/LiveChanges.h"
#include "vibe/model/StretchedAudio.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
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
    Offline renders wait for the copy (WarpedAudioHold). Clip.warp.state says whether it is ready; that is the engine's
    state, not the project's: it is not saved, not undone and not compared by version.diff.

    Stored in the clip's state as `vibeWarpSourceBpm`; absent = not warped, so older projects are unchanged.

    Warp markers (T-134, WarpMarkers.h) pin moments of the file to beats. The copy is then stretched unevenly; the rest
    stays as described. Until it is ready the clip plays the file at one speed, so it is only roughly in time.

    Pitch (T-133). Any audio clip, warped or not, can have another pitch: the copy it plays is then also shifted. A clip
    that is not warped gets a copy of the file's own length, so nothing else about the clip changes. Until that copy is
    ready it plays the file at its own pitch. Stored as `vibePitchSemitones` and `vibePitchCents`; absent = 0.

    Like the helpers in Clips.h, mutating functions record their changes in the Edit's UndoManager and do not
    validate their arguments (command handlers do). Message thread only.
*/

/** Range of the source tempo; the same as the project tempo's. */
inline constexpr double minSourceBpm = 20.0;
inline constexpr double maxSourceBpm = 999.0;

/** Range of a clip's pitch. */
inline constexpr int maxPitchSemitones = 24;
inline constexpr double maxPitchCents = 50.0;

/** How much higher than its file a clip sounds. */
struct ClipPitch
{
    int semitones = 0;
    double cents = 0.0; ///< on top of the semitones

    [[nodiscard]] bool isShifted() const noexcept { return semitones != 0 || !juce::exactlyEqual (cents, 0.0); }
    bool operator== (const ClipPitch&) const = default;
};

[[nodiscard]] ClipPitch clipPitch (const tracktion::Clip& clip);

/** Changes the pitch and nothing else. */
void setClipPitch (tracktion::WaveAudioClip& clip, const ClipPitch& pitch, ChangeMode mode);

/** The stored pitch, for live gestures. */
[[nodiscard]] std::vector<StoredValue> pitchValues (tracktion::WaveAudioClip& clip);

/** The pitch as reported by project.get, with the state of the shifted copy; nullopt for the file's own pitch. */
[[nodiscard]] std::optional<schema::ClipPitch> toSchemaPitch (tracktion::WaveAudioClip& clip);

/** The tempo of a warped clip's file, or nullopt if the clip is not warped. */
[[nodiscard]] std::optional<double> warpSourceBpm (const tracktion::Clip& clip);

/** The warp as reported by project.get, with the state of the stretched copy. */
[[nodiscard]] std::optional<schema::ClipWarp> toSchemaWarp (tracktion::WaveAudioClip& clip);

/** Stores the source tempo and changes nothing else (WarpMarkers.h). */
void setWarpSourceBpm (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm);

/** Song seconds per second of the clip's file at the current tempo: 1 for a clip that is not warped. With warp markers
    it only holds outside them, see contentMap() (WarpMarkers.h). */
[[nodiscard]] double contentStretch (tracktion::WaveAudioClip& clip);

/** What setClipWarp() would multiply the clip's content by, in beats (1 = nothing moves). */
[[nodiscard]] double warpBeatsFactor (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm);

/** Warps the clip with this source tempo, or stops warping it (nullopt). The clip keeps its start and the part of the
    file it plays, so its length in beats changes by warpBeatsFactor(). A looped clip keeps its length; its loop keeps
    the part of the file that repeats. Fades keep their length. Not for a clip with warp markers: setWarpWithMarkers().
   */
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

/** Tries the clip's stretched copy again if it failed. Records nothing. */
void retryFailedStretch (tracktion::WaveAudioClip& clip);

/** Clips whose stretched copies are not ready within the wait limit (StretchedAudioCache). */
struct PendingStretch
{
    std::vector<std::string> clipIds;
    double estimatedSeconds = 0.0; ///< about how long until they are ready
};

/** Makes sure every warped or pitched clip of `edit` has its stretched copy, waiting for it if needed (the message loop
   runs meanwhile), and keeps the copies while the returned object exists. For offline renders of any Edit. Waits at
   most for the cache's wait limit (StretchedAudioCache::User::waitUntilReady()). */
class WarpedAudioHold final
{
public:
    /** `trackIds`: only the clips directly on these tracks (EditItemIDs). */
    explicit WarpedAudioHold (tracktion::Edit& edit,
                              const std::optional<std::set<juce::String>>& trackIds = std::nullopt);
    ~WarpedAudioHold();
    WarpedAudioHold (const WarpedAudioHold&) = delete;
    WarpedAudioHold& operator= (const WarpedAudioHold&) = delete;

    /** Why the copies are not there; empty if everything is ready. */
    [[nodiscard]] const std::string& error() const noexcept { return problem; }
    /** Set if error() is only that it would take too long. */
    [[nodiscard]] const std::optional<PendingStretch>& pending() const noexcept { return pendingStretch; }

private:
    std::unique_ptr<StretchedAudioCache::User> user;
    std::string problem;
    std::optional<PendingStretch> pendingStretch;
};

/** Keeps the stretched copies of the open project's warped and pitched clips up to date and rebuilds the playback graph
   when what a clip plays has changed. Owned by the Project. */
class WarpSync final : private StretchedAudioCache::User
{
public:
    WarpSync (tracktion::Edit& edit, StretchedAudioCache& cache);

    /** Call after every change of the project (Project::settlePendingChanges()). Also tries the failed copies of
        changed clips again. Records nothing. */
    void update();

    /** True while a clip waits for its stretched copy. */
    [[nodiscard]] bool isStretching();

    /** True while a clip's copy is missing: being made or failed. */
    [[nodiscard]] bool lacksCopies() const noexcept;

    /** For a command that renders the project and could wait before it starts: true while copies are being made that
        will be ready within the wait limit. `trackIds`: only the clips of these tracks and in these groups.
       `retryFailed`: first tries failed copies again. */
    [[nodiscard]] bool shouldWaitBeforeRender (const std::optional<std::vector<std::string>>& trackIds,
                                               bool retryFailed);

    /** True once after the state of a clip's copy (Clip.warp.state) changed without a change of the clip or tempo. */
    [[nodiscard]] bool takeStateChange() noexcept { return std::exchange (stateChanged, false); }

private:
    /** What is known of a clip that needs a stretched copy. */
    struct ClipState
    {
        StretchRequest request;
        std::vector<double> place; ///< position, offset, loop: a change is a reason to try a failed copy again
        StretchStatus status;
    };

    void stretchedAudioChanged() override;
    [[nodiscard]] std::map<std::string, ClipState> currentStates();
    void noteStates();
    [[nodiscard]] std::vector<juce::String> playedFiles();
    void keepFilesOpen();

    tracktion::Edit& edit;
    StretchedAudioCache& cache;
    /** The files that warped and pitched clips play, by path. Tracktion opens a file up to 20 ms after a graph first
       reads it and plays silence until then; a file that is open already sounds from the first sample. */
    std::map<juce::String, tracktion::AudioFileCache::Reader::Ptr> openFiles;
    std::vector<juce::String> lastPlayed;        ///< clip and stretched copy, for each clip that needs one
    std::map<std::string, ClipState> lastStates; ///< by clip id
    bool stateChanged = false;
};
} // namespace vibe::model
