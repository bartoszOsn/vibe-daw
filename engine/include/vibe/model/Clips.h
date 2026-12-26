#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::model
{
/**
    MIDI clip and note helpers on a tracktion::Edit (T-015).

    Time: commands use beats (quarter notes, 0 = song start). Tracktion stores clip positions in seconds, so
    clip start/length are converted with the Edit's tempo sequence and reported rounded to
    beatReportResolution (so the same beat value always reads back identically). Note positions are stored
    by Tracktion in beats relative to the clip start and reported exactly.

    Note ids: Tracktion's MidiNote has no persistent id, so every note's ValueTree carries the property
    noteIdProperty() ("vibeNoteId" = "n<k>"), and the clip's ValueTree carries nextNoteIdProperty() (the next
    k). Both are saved with the Edit and changed through the UndoManager, so ids survive save/open and
    undo/redo. Ids are unique within a clip; a removed note's id is not reused while that removal is in the
    undo history's past.

    Mutating functions record their changes in the Edit's UndoManager and do not validate their arguments
    (command handlers do). Message thread only.
*/

/** Clip positions are reported rounded to this many beats (1e-9 beat is far below one sample). */
inline constexpr double beatReportResolution = 1.0e-9;

/** `beats` rounded to beatReportResolution, the one rounding used for every reported beat value (clip
    positions, loop/playhead positions, edited note positions). Computed as round(beats * 1e9) / 1e9: dividing
    by the exact integer 1e9 (instead of multiplying by 1e-9) yields the double closest to the decimal value,
    e.g. exactly 1.035 or 10.5. Never returns -0. */
[[nodiscard]] double roundBeats (double beats);

/** Tolerance in beats when checking whether two clips overlap (absorbs beat <-> seconds rounding). */
inline constexpr double clipOverlapTolerance = 1.0e-6;

/** A clip must be longer than this many beats to be a real clip: clip.split refuses parts this short and
    clip.setOffset refuses to shorten an audio clip to this length or less (T-094). */
inline constexpr double minClipLengthBeats = clipOverlapTolerance;

/** Maximum length of a clip name in characters. */
inline constexpr int maxClipNameLength = 64;

/** ValueTree property of a note holding its id. */
[[nodiscard]] const juce::Identifier& noteIdProperty();

/** ValueTree property of a MIDI clip holding the number used for the next note id. */
[[nodiscard]] const juce::Identifier& nextNoteIdProperty();

/** Clip range in beats on the song timeline. */
struct BeatSpan
{
    double start = 0.0;
    double end = 0.0;
};

/** The MIDI clip on an arrangement track with this id (EditItemID as string), or nullptr. */
[[nodiscard]] tracktion::MidiClip* findMidiClip (tracktion::Edit& edit, std::string_view clipId);

/** The MIDI or audio clip on an arrangement track with this id, or nullptr. */
[[nodiscard]] tracktion::Clip* findClip (tracktion::Edit& edit, std::string_view clipId);

/** The arrangement track holding `clip`, or nullptr. */
[[nodiscard]] tracktion::AudioTrack* trackOf (tracktion::Clip& clip);

/** Clip range in beats (unrounded). */
[[nodiscard]] BeatSpan clipSpan (tracktion::Clip& clip);

/** Converts a beat position to Edit time (seconds). */
[[nodiscard]] tracktion::TimePosition beatsToTime (tracktion::Edit& edit, double beats);

/** End of the last clip on any arrangement track (Edit time), or nothing if there are no clips: the end of the
    "song" range of project.render and analysis.analyze. */
[[nodiscard]] std::optional<tracktion::TimePosition> songEnd (tracktion::Edit& edit);

/** True if [start, end) in beats ends no later than the Edit's maximum length. */
[[nodiscard]] bool fitsInEdit (tracktion::Edit& edit, const BeatSpan& span);

/** First clip on `track` (other than `ignore`) whose range overlaps `span` by more than clipOverlapTolerance;
    clips that only touch do not overlap. nullptr if none. */
[[nodiscard]] tracktion::Clip* findOverlappingClip (tracktion::AudioTrack& track, const BeatSpan& span,
                                                    const tracktion::Clip* ignore = nullptr);

/** Maximum number of clips Tracktion allows on one track. */
[[nodiscard]] int maxClipsPerTrack (tracktion::Edit& edit);

/** Why `name` cannot be a clip name (blank, too long), or nullopt. */
[[nodiscard]] std::optional<std::string> clipNameProblem (const juce::String& name);

/** The clip as reported by project.get (start/length rounded, noteCount, notesHash, color, muted). */
[[nodiscard]] schema::Clip toSchemaClip (tracktion::MidiClip& clip);

/** `clip` as reported by project.get, whatever its kind (MIDI or audio; see the overloads). */
[[nodiscard]] schema::Clip toSchemaClip (tracktion::Clip& clip);

/** MIDI and audio clips of `track` as schema clips, ordered by start, then id. Other clip types are skipped. */
[[nodiscard]] std::vector<schema::Clip> clipList (tracktion::AudioTrack& track);

/** Creates an empty MIDI clip on `track` covering `span`. Returns nullptr if Tracktion refused. */
tracktion::MidiClip::Ptr insertMidiClip (tracktion::AudioTrack& track, const juce::String& name, const BeatSpan& span);

/** Moves `clip` to `span.start` (keeping its length and content) on `target` (may be its current track). */
void moveClip (tracktion::Clip& clip, tracktion::AudioTrack& target, double startBeats);

/** Sets the clip end to start + lengthBeats; content stays where it is. */
void resizeClip (tracktion::Clip& clip, double lengthBeats);

/** Notes of `clip` ordered by start, then pitch, then id. */
[[nodiscard]] std::vector<schema::Note> noteList (tracktion::MidiClip& clip);

/** The note of `clip` with this id, or nullptr. */
[[nodiscard]] tracktion::MidiNote* findNote (tracktion::MidiClip& clip, std::string_view noteId);

/** Adds `notes` (validated by the caller; velocity default 100) and returns their new ids in order. */
std::vector<std::string> addNotes (tracktion::MidiClip& clip, const std::vector<schema::NoteInput>& notes);

/** Splits each of `notes` (notes of `clip` that start before `beat` and end after it) at `beat`: the note keeps its id
    and ends there, a new note with everything else the same goes on from there to the old end. Returns the ids of the
    new notes in the order of `notes`. */
std::vector<std::string> splitNotes (tracktion::MidiClip& clip, const std::vector<tracktion::MidiNote*>& notes,
                                     double beat);

/** Gives every note without an id (e.g. from a foreign Edit) a new one, without recording undo actions.
    For freshly loaded Edits only. */
void assignMissingNoteIds (tracktion::Edit& edit);

/** Sorts the children of every clip track's state the way Tracktion's ClipOwner::ClipList does asynchronously
    after a clip is added or moved (automation tracks, clips by start, plugins, ...), recording the moves in
    `undoManager`. Used by Project::settlePendingChanges(); changes nothing if already sorted. */
void sortClipsLikeTracktion (tracktion::Edit& edit, juce::UndoManager* undoManager);

/** Default note velocity when notes.add omits it. */
inline constexpr int defaultNoteVelocity = 100;
} // namespace vibe::model
