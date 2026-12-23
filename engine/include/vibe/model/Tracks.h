#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string_view>
#include <vector>

namespace vibe::model
{
/**
    Track helpers on a tracktion::Edit (docs/ARCHITECTURE.md §3, T-009, T-122).

    displayTracks() is the one way to walk the tracks: MIDI, audio and return tracks and groups in display order
    (tree order, depth first), a group directly before its tracks. Its positions are the track indexes of the
    commands. arrangementTracks() are the ones that are tracktion::AudioTracks (everything but groups): the only
    tracks with clips, inputs and sends. What every channel has (devices, fader, mute, solo, automation) takes a
    tracktion::Track.

    MIDI, audio and return tracks are all AudioTracks in Tracktion. Their kind is our metadata: the property
    trackKindProperty() ("vibeKind" = "midi" | "audio" | "return") on the track's ValueTree, so it is saved with the
    Edit. A track without the property (e.g. from a foreign Edit) is an audio track.

    A group (T-122) is a tracktion::FolderTrack whose state holds its tracks' states. Its fader (Mixer.h) makes it a
    Tracktion submix folder: the sum of its tracks runs through its devices, volume and pan, then into the enclosing
    group or the master. Muting a group silences its tracks (and their sends); while it is soloed all of them play,
    and a soloed track inside it plays through it. Groups can be nested; return tracks are never in a group (they
    receive from tracks of any group).

    Mutating functions record their changes in the Edit's UndoManager (one undo step when called
    inside one dispatcher transaction). They do not validate their arguments; command handlers do.
    Message thread only.
*/

/** Name of the ValueTree property holding the track kind. */
[[nodiscard]] const juce::Identifier& trackKindProperty();

/** Maximum length of a track name in characters (Tracktion truncates longer names). */
inline constexpr int maxTrackNameLength = 64;

/** All tracks, groups included, top to bottom (see above). */
[[nodiscard]] juce::Array<tracktion::Track*> displayTracks (tracktion::Edit& edit);

/** The displayTracks() that are not groups. */
[[nodiscard]] juce::Array<tracktion::AudioTrack*> arrangementTracks (tracktion::Edit& edit);

/** The track or group with this id (EditItemID as string), or nullptr. */
[[nodiscard]] tracktion::Track* findTrack (tracktion::Edit& edit, std::string_view trackId);

/** The track with this id, or nullptr also if it is a group. */
[[nodiscard]] tracktion::AudioTrack* findAudioTrack (tracktion::Edit& edit, std::string_view trackId);

[[nodiscard]] schema::TrackKind trackKind (const tracktion::Track& track);

[[nodiscard]] bool isGroup (const tracktion::Track& track);

/** The group the track is directly in, or nullptr. */
[[nodiscard]] tracktion::FolderTrack* parentGroup (const tracktion::Track& track);

/** The track as reported by project.get / track.list, including its clips (see Clips.h). */
[[nodiscard]] schema::Track toSchemaTrack (const tracktion::Track& track);

/** All tracks as schema tracks, top to bottom. */
[[nodiscard]] std::vector<schema::Track> trackList (tracktion::Edit& edit);

/** Why `name` cannot be a track name, or nullopt if it can. Rules: not blank, at most
    maxTrackNameLength characters, not "Track <number>" and, for a group, not "Folder <number>" or
    "Submix <number>" (Tracktion clears such names and shows a positional "Track N" instead). */
[[nodiscard]] std::optional<std::string> trackNameProblem (const juce::String& name, schema::TrackKind kind);

/** How many tracks (groups included) the Edit can hold (Tracktion's EditLimits::maxNumTracks minus the global
    tracks such as master and tempo). */
[[nodiscard]] int maxArrangementTracks (tracktion::Edit& edit);

/** "MIDI <n>" / "Audio <n>" / "Return <n>" / "Group <n>" with the smallest n >= 1 not used as a name by any track. */
[[nodiscard]] juce::String defaultTrackName (tracktion::Edit& edit, schema::TrackKind kind);

/** The group that a track inserted at `index` joins: the one of the track now at `index`, which it is placed in
    front of; nullptr = none. */
[[nodiscard]] tracktion::FolderTrack* groupAt (tracktion::Edit& edit, int index);

/** Inserts a new empty track (not a group) at `index` (0 = top, 0..number of tracks), in groupAt (index). Returns the
    new track. */
tracktion::AudioTrack::Ptr insertTrack (tracktion::Edit& edit, schema::TrackKind kind, const juce::String& name,
                                        int index);

/** Why `track` cannot move to `index`, or nullopt if it can. Moves of groups and into or out of a group come with
    T-123. */
[[nodiscard]] std::optional<std::string> trackMoveProblem (tracktion::Edit& edit, tracktion::Track& track, int index);

/** Moves `track` so that it ends up at `index` (0..number of tracks - 1). No-op if already there. */
void moveTrack (tracktion::Edit& edit, tracktion::Track& track, int index);

/** Puts `tracks` (at least one; no returns; all in the same group or all in none) into a new group, in display order,
    at the place of the topmost one. The tracks keep their ids and contents. Returns the group. */
tracktion::FolderTrack::Ptr groupTracks (tracktion::Edit& edit, const std::vector<tracktion::Track*>& tracks,
                                         const juce::String& name);

/** Puts the group's tracks in its place and removes the group (with its devices, fader and automation). */
void ungroupTracks (tracktion::Edit& edit, tracktion::FolderTrack& group);
} // namespace vibe::model
