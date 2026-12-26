#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
/**
    Clip looping (T-119, docs/decisions/T-119.md), on Tracktion's clip loop.

    A looped clip repeats the content range [start, start + length) from the clip start to the clip end. `offset` is the
    place inside the loop where the clip starts, so repeat k begins at the song position clipStart - offset + k *
   length. Content positions are beats: for MIDI the beats of the stored notes (notes are stored once), for audio a
   position in the source file.

    Storage. MIDI: Tracktion's loopStartBeats / loopLengthBeats and the clip offset (seconds). Audio without warp:
    loopStart / loopLength / offset in seconds, because the file plays at its natural speed. Across a tempo change
    the length and the offset keep their beats and an audio loop keeps its start in the file (restoreClipLoops()).
    A warped audio clip (ClipWarp.h) stores the same three values in seconds of its stretched file; all of them keep
    their beats (restoreWarpedClips()).

    The stored offset can be more than one loop length (after clip.split): repeats are counted from where they began
    before the split. clipLoop() wraps it.

    The offset of a clip that is not looped keeps its old meaning (audio: position in the file; MIDI: always 0).

    Like the helpers in Clips.h, mutating functions record their changes in the Edit's UndoManager and do not
    validate their arguments (command handlers do). Message thread only.
*/

/** Shortest loop in beats (a 64th note). */
inline constexpr double minClipLoopLengthBeats = 0.0625;

/** All in beats, unrounded; 0 <= offset < length. */
struct ClipLoop
{
    double start = 0.0;
    double length = 0.0;
    double offset = 0.0;
};

/** The loop of a MIDI or audio clip, or nullopt if it is not looped. */
[[nodiscard]] std::optional<ClipLoop> clipLoop (tracktion::Clip& clip);

/** The loop as reported by project.get (rounded with roundBeats()). */
[[nodiscard]] std::optional<schema::ClipLoop> toSchemaLoop (tracktion::Clip& clip);

/** Content position (beats) that plays at the clip start, whether the clip is looped or not. */
[[nodiscard]] double contentAtClipStart (tracktion::Clip& clip);

/** End of the clip's content range that can sound, in note beats: the loop end, or the clip length without a loop. */
[[nodiscard]] double playedNotesEnd (tracktion::MidiClip& clip);

/** Song position of note beat 0 on the grid of the first repeat (the next one if it begins before the song), or the
   clip start without a loop. The piano roll shows the notes there (contentOrigin in ui/src/pianoroll/noteRange.ts). */
[[nodiscard]] double noteGridOrigin (tracktion::MidiClip& clip);

/** Loops [startBeats, startBeats + lengthBeats) of the content, or changes the loop. The clip keeps its start and
    length, and content inside the loop that played at the clip start keeps its song position. */
void setClipLoop (tracktion::Clip& clip, double startBeats, double lengthBeats);

/** Stops looping. The first repeat (from the clip start to the end of the loop) keeps sounding as before and the clip
    is shortened to it, for audio also to the end of the file. MIDI notes are rebased so the content starts at 0
    again: a note already sounding at the clip start is shortened to start there, earlier notes are removed; returns
    the ids of the removed notes (notes.list order). If nothing of the content remains after the clip start (audio: the
    clip starts in the silence after the file end), the clip plays from the loop start instead. */
std::vector<std::string> removeClipLoop (tracktion::Clip& clip);

/** Moves the start of a looped clip to `startBeats` (before its end); the end and every repeat keep their song
    position. */
void setLoopedClipStart (tracktion::Clip& clip, double startBeats);

/** A looped clip's place and loop in beats, taken before a tempo map change (warped clips: see ClipWarp.h). */
struct StoredClipLoop
{
    tracktion::Clip::Ptr clip;
    double clipStart = 0.0;
    double clipEnd = 0.0;
    ClipLoop loop;
    double beatsPerSecond = 0.0;
};
[[nodiscard]] std::vector<StoredClipLoop> storedClipLoops (tracktion::Edit& edit);

/** After a tempo map change: gives each looped clip whose tempo changed its old place, loop length and loop offset in
    beats (recorded in the UndoManager, in the tempo change's transaction). */
void restoreClipLoops (const std::vector<StoredClipLoop>& loops);
} // namespace vibe::model
