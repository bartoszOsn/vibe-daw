// The clip's notes in the piano roll, the notes being added, and the rubber band of a box selection.
import type { Note, NoteInput } from "@vibe-daw/schema";
import { type CSSProperties, memo } from "react";
import { DEFAULT_VELOCITY } from "./notePreview";
import type { SelectionBox } from "./tools/gesture";
import { type NotesRange, isInRange } from "./noteRange";
import { noteName, pitchTop } from "./pianoRollMath";
import "./Notes.css";

/** Position and size of a note; a very short one is still 2 px wide. */
function noteStyle(
  note: NoteInput,
  offsetBeats: number,
  pixelsPerBeat: number,
  rowHeight: number,
): CSSProperties {
  return {
    left: `${String((offsetBeats + note.start) * pixelsPerBeat)}px`,
    top: `${String(pitchTop(note.pitch, rowHeight))}px`,
    "--note-width": `${String(Math.max(note.length * pixelsPerBeat, 2))}px`,
    height: `${String(rowHeight)}px`,
    "--note-velocity": String((note.velocity ?? DEFAULT_VELOCITY) / 127),
  } as CSSProperties;
}

/** Clip-relative beats for labels, e.g. 1.5 -> "1.5", 0.333333 -> "0.333". */
function formatBeats(beats: number): string {
  return String(Math.round(beats * 1000) / 1000);
}

function noteLabel(note: Note, selected: boolean, outside: boolean): string {
  const length = formatBeats(note.length);
  return [
    noteName(note.pitch),
    `start beat ${formatBeats(note.start)}`,
    `length ${length} ${length === "1" ? "beat" : "beats"}`,
    `velocity ${String(note.velocity)}`,
    ...(note.muted ? ["muted"] : []),
    ...(outside ? ["outside the loop"] : []),
    ...(selected ? ["selected"] : []),
  ].join(", ");
}

export const Notes = memo(function Notes({
  notes,
  selected,
  loop,
  offsetBeats,
  pixelsPerBeat,
  rowHeight,
}: {
  notes: readonly Note[];
  selected: ReadonlySet<string>;
  /** The loop of a looped clip: notes that are not heard in it are dimmed. */
  loop: NotesRange | null;
  /** Song beat of content beat 0 minus the first shown beat. */
  offsetBeats: number;
  pixelsPerBeat: number;
  rowHeight: number;
}) {
  return (
    <div className="pianoroll-notes" role="listbox" aria-multiselectable="true" aria-label="Notes">
      {notes.map((note) => {
        const isSelected = selected.has(note.id);
        const outside = loop !== null && !isInRange(note, loop);
        return (
          <div
            key={note.id}
            className="pianoroll-note"
            style={noteStyle(note, offsetBeats, pixelsPerBeat, rowHeight)}
            role="option"
            aria-selected={isSelected}
            aria-label={noteLabel(note, isSelected, outside)}
            title={`${noteName(note.pitch)} · velocity ${String(note.velocity)}${note.muted ? " · muted" : ""}${outside ? " · outside the loop, not heard" : ""}`}
            data-testid="pianoroll-note"
            data-note-id={note.id}
            data-pitch={note.pitch}
            data-start={note.start}
            data-length={note.length}
            data-velocity={note.velocity}
            data-muted={note.muted}
            data-selected={isSelected}
            data-outside={outside || undefined}
          >
            <div className="pianoroll-note-edge" data-note-zone="start" data-testid="pianoroll-note-start" />
            <div className="pianoroll-note-edge" data-note-zone="end" data-testid="pianoroll-note-edge" />
          </div>
        );
      })}
    </div>
  );
});

/** Notes the engine does not have yet. They let the mouse through, because there is nothing to edit yet. */
export function DraftNotes({
  notes,
  offsetBeats,
  pixelsPerBeat,
  rowHeight,
}: {
  notes: readonly NoteInput[];
  offsetBeats: number;
  pixelsPerBeat: number;
  rowHeight: number;
}) {
  return notes.map((note, index) => (
    <div
      key={index}
      className="pianoroll-note pianoroll-note-draft"
      style={noteStyle(note, offsetBeats, pixelsPerBeat, rowHeight)}
      aria-hidden="true"
      data-testid="pianoroll-draft"
      data-pitch={note.pitch}
      data-start={note.start}
      data-length={note.length}
      data-muted={note.muted ?? false}
    />
  ));
}

export function SelectionRect({ box }: { box: SelectionBox }) {
  return (
    <div
      className="pianoroll-selection-box"
      data-testid="pianoroll-selection-box"
      style={{
        left: `${String(box.left)}px`,
        top: `${String(box.top)}px`,
        width: `${String(box.width)}px`,
        height: `${String(box.height)}px`,
      }}
    />
  );
}
