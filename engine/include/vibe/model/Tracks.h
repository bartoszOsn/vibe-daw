#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string_view>

namespace vibe::model
{
/**
    Track helpers on a tracktion::Edit (docs/ARCHITECTURE.md §3, T-009).

    Arrangement tracks are the Edit's tracktion::AudioTracks in tree order (MIDI and audio tracks are
    both AudioTracks in Tracktion). The track kind is our metadata: the property trackKindProperty()
    ("vibeKind" = "midi" | "audio") on the track's ValueTree, so it is saved with the Edit. A track
    without the property (e.g. from a foreign Edit) is an audio track.

    Mutating functions record their changes in the Edit's UndoManager (one undo step when called
    inside one dispatcher transaction). They do not validate their arguments; command handlers do.
    Message thread only.
*/

/** Name of the ValueTree property holding the track kind. */
[[nodiscard]] const juce::Identifier& trackKindProperty();

/** Maximum length of a track name in characters (Tracktion truncates longer names). */
inline constexpr int maxTrackNameLength = 64;

/** Arrangement tracks, top to bottom. */
[[nodiscard]] juce::Array<tracktion::AudioTrack*> arrangementTracks (tracktion::Edit& edit);

/** The arrangement track with this id (EditItemID as string), or nullptr. */
[[nodiscard]] tracktion::AudioTrack* findTrack (tracktion::Edit& edit, std::string_view trackId);

[[nodiscard]] schema::TrackKind trackKind (const tracktion::AudioTrack& track);

/** The track as reported by project.get / track.list, including its clips (see Clips.h). */
[[nodiscard]] schema::Track toSchemaTrack (const tracktion::AudioTrack& track);

/** All arrangement tracks as schema tracks, top to bottom. */
[[nodiscard]] std::vector<schema::Track> trackList (tracktion::Edit& edit);

/** Why `name` cannot be a track name, or nullopt if it can. Rules: not blank, at most
    maxTrackNameLength characters, not "Track <number>" (Tracktion clears such names and shows a
    positional "Track N" instead). */
[[nodiscard]] std::optional<std::string> trackNameProblem (const juce::String& name);

/** How many arrangement tracks the Edit can hold (Tracktion's EditLimits::maxNumTracks minus the global
    tracks such as master and tempo). */
[[nodiscard]] int maxArrangementTracks (tracktion::Edit& edit);

/** "MIDI <n>" / "Audio <n>" with the smallest n >= 1 not used as a name by any arrangement track. */
[[nodiscard]] juce::String defaultTrackName (tracktion::Edit& edit, schema::TrackKind kind);

/** Inserts a new empty track at `index` (0 = top, 0..number of tracks). Returns the new track. */
tracktion::AudioTrack::Ptr insertTrack (tracktion::Edit& edit, schema::TrackKind kind, const juce::String& name,
                                        int index);

/** Moves `track` so that it ends up at `index` (0..number of tracks - 1). No-op if already there. */
void moveTrack (tracktion::Edit& edit, tracktion::AudioTrack& track, int index);
} // namespace vibe::model
