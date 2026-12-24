// What the mouse tools of the piano roll share (T-170). A tool is a function that looks at a press in the note
// area or the velocity lane and returns the gesture it starts, or null if the press is done at once or not for
// it. useNoteEditing owns the pointer (capture, one step per animation frame, release, cancel) and calls the
// gesture with the latest EditContext, so a gesture never works with values from an older render.
import type { Clip, Note } from "@vibe-daw/schema";
import type { Dispatch, SetStateAction } from "react";
import type { DragEdit } from "../noteEditing";
import type { NotePreview } from "../notePreview";
import { TOP_PITCH } from "../pianoRollMath";
import type { NoteCommands } from "../useNoteCommands";

/** Pointer movement (px) below which a press counts as a click, not a drag. */
const DRAG_THRESHOLD_PX = 3;

export type EditMode = "select" | "draw";

/** Rubber band of a box selection in note-area px. */
export interface SelectionBox {
  left: number;
  top: number;
  width: number;
  height: number;
}

/** Everything a tool or shortcut may read and do; the values are those of the latest render. */
export interface EditContext {
  clip: Clip;
  /** Grid step in beats used for drawing, snapping, arrow keys and quantize. */
  snapStep: number;
  pixelsPerBeat: number;
  rowHeight: number;
  /** First shown song beat (left edge of the note area). */
  rangeStart: number;
  mode: EditMode;
  setMode: Dispatch<SetStateAction<EditMode>>;
  /** The notes of the latest notes.list reply. */
  engineNotes: readonly Note[];
  /** The latest engine notes plus the edits still in flight: what the next edit starts from. */
  currentNotes: () => readonly Note[];
  selected: ReadonlySet<string>;
  setSelected: Dispatch<SetStateAction<ReadonlySet<string>>>;
  /** Preview of a drag on top of the notes (null = none). */
  setDrag: Dispatch<SetStateAction<DragEdit | null>>;
  setBox: Dispatch<SetStateAction<SelectionBox | null>>;
  commands: NoteCommands;
  /** Plays notes; null while the headphones switch is off. */
  preview: NotePreview | null;
}

/** Position in px from the top-left corner of the element the gesture started on. */
export interface PointerPoint {
  x: number;
  y: number;
}

export interface Press extends PointerPoint {
  /** Shift, Ctrl or Cmd: add to the selection. */
  additive: boolean;
}

export interface GridPress extends Press {
  /** The pressed note, or null on empty space. */
  noteId: string | null;
  /** True on the right edge grip of the note. */
  onEdge: boolean;
}

export interface PointerGesture {
  /** A new pointer position; also called with the release position before end(commit = true). */
  move: (context: EditContext, point: PointerPoint) => void;
  /** The press ended: released (`commit`) or cancelled. Clears the gesture's preview. */
  end: (context: EditContext, commit: boolean) => void;
}

/** Tells a drag from a click: false until the pointer has moved DRAG_THRESHOLD_PX away, then true for good. */
export function dragDetector(start: PointerPoint): (point: PointerPoint) => boolean {
  let dragging = false;
  return ({ x, y }) => {
    dragging ||= Math.hypot(x - start.x, y - start.y) >= DRAG_THRESHOLD_PX;
    return dragging;
  };
}

/** Song beat and pitch under a point in note-area px. */
export function beatPitchAt(context: EditContext, { x, y }: PointerPoint): [number, number] {
  const pitch = TOP_PITCH - Math.floor(y / context.rowHeight);
  return [context.rangeStart + x / context.pixelsPerBeat, Math.min(TOP_PITCH, Math.max(0, pitch))];
}
