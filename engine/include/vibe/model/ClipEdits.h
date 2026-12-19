#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <string_view>

namespace vibe::model
{
/**
    MIDI clip editing helpers on a tracktion::Edit (T-020): duplicate, split, color.

    Like the helpers in Clips.h, mutating functions record their changes in the Edit's UndoManager and do not
    validate their arguments (command handlers do). Message thread only.

    New clips made here get new note ids n1, n2, ... in notes.list order (start, pitch, id); each note keeps
    every other property of its ValueTree (e.g. Tracktion's note mute flag). Only notes are carried into the
    new clip of a split; controller and sysex events (never created by Vibe commands) stay in the first part.
*/

/** The clip color as reported by project.get: "#RRGGBB" (uppercase hex, alpha ignored). */
[[nodiscard]] std::string clipColourString (const tracktion::Clip& clip);

/** Parses "#RRGGBB" (hex digits in either case) into an opaque colour, or nullopt if `text` has another form. */
[[nodiscard]] std::optional<juce::Colour> parseClipColour (std::string_view text);

/** Copies `source` (state, name, colour, mute, notes with new ids) onto `target` (a MIDI track, may be the
    source's own track) starting at `startBeats`, keeping its length. Returns nullptr if Tracktion refused. */
tracktion::MidiClip::Ptr duplicateMidiClip (tracktion::MidiClip& source, tracktion::AudioTrack& target,
                                            double startBeats);

/** Splits `clip` at the song position `beat` (strictly inside the clip): `clip` ends at `beat`, and a new clip
    from `beat` to the old end receives the notes that start at or after the split (rebased, new ids); notes
    crossing the split are shortened to end at it. Returns the new clip, or nullptr if Tracktion refused. */
tracktion::MidiClip::Ptr splitMidiClip (tracktion::MidiClip& clip, double beat);
} // namespace vibe::model
