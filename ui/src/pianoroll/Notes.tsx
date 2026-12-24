// The clip's notes in the piano roll, and the rubber band of a box selection.
import type { Note } from "@vibe-daw/schema";
import { type CSSProperties, memo } from "react";
import type { SelectionBox } from "./tools/gesture";
import { noteName, pitchTop } from "./pianoRollMath";

/** Clip-relative beats for labels, e.g. 1.5 -> "1.5", 0.333333 -> "0.333". */
function formatBeats(beats: number): string {
  return String(Math.round(beats * 1000) / 1000);
}

function noteLabel(note: Note, selected: boolean): string {
  const length = formatBeats(note.length);
  return [
    noteName(note.pitch),
    `start beat ${formatBeats(note.start)}`,
    `length ${length} ${length === "1" ? "beat" : "beats"}`,
    `velocity ${String(note.velocity)}`,
    ...(note.muted ? ["muted"] : []),
    ...(selected ? ["selected"] : []),
  ].join(", ");
}

export const Notes = memo(function Notes({
  notes,
  selected,
  offsetBeats,
  pixelsPerBeat,
  rowHeight,
}: {
  notes: readonly Note[];
  selected: ReadonlySet<string>;
  /** Song beat of the clip start minus the first shown beat. */
  offsetBeats: number;
  pixelsPerBeat: number;
  rowHeight: number;
}) {
  return (
    <div className="pianoroll-notes" role="listbox" aria-multiselectable="true" aria-label="Notes">
      {notes.map((note) => {
        const style = {
          left: `${String((offsetBeats + note.start) * pixelsPerBeat)}px`,
          top: `${String(pitchTop(note.pitch, rowHeight))}px`,
          width: `${String(Math.max(note.length * pixelsPerBeat, 2))}px`,
          height: `${String(rowHeight)}px`,
          "--note-velocity": String(note.velocity / 127),
        } as CSSProperties;
        const isSelected = selected.has(note.id);
        return (
          <div
            key={note.id}
            className="pianoroll-note"
            style={style}
            role="option"
            aria-selected={isSelected}
            aria-label={noteLabel(note, isSelected)}
            title={`${noteName(note.pitch)} · velocity ${String(note.velocity)}${note.muted ? " · muted" : ""}`}
            data-testid="pianoroll-note"
            data-note-id={note.id}
            data-pitch={note.pitch}
            data-start={note.start}
            data-length={note.length}
            data-velocity={note.velocity}
            data-muted={note.muted}
            data-selected={isSelected}
          >
            <div className="pianoroll-note-edge" data-testid="pianoroll-note-edge" />
          </div>
        );
      })}
    </div>
  );
});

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
