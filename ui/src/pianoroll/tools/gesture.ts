// What the mouse tools of the piano roll share (T-170). A tool is a function that looks at a press in the note
// area or the velocity lane and returns the gesture it starts, or null if the press is done at once or not for
// it. useNoteEditing owns the pointer (capture, one step per animation frame, release, cancel) and calls the
// gesture with the latest EditContext, so a gesture never works with values from an older render.
import type { Clip, Note, NoteInput } from "@vibe-daw/schema";
import type { Dispatch, SetStateAction } from "react";
import type { DragEdit, GridStep } from "../noteEditing";
import type { NotePreview } from "../notePreview";
import { TOP_PITCH } from "../pianoRollMath";
import type { NoteClipboard } from "../useNoteClipboard";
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
  /** Notes sent to the engine that it has not listed yet; they are shown, but cannot be edited. */
  currentAddedNotes: () => readonly NoteInput[];
  selected: ReadonlySet<string>;
  setSelected: Dispatch<SetStateAction<ReadonlySet<string>>>;
  /** Preview of a drag on top of the notes (null = none). */
  setDrag: Dispatch<SetStateAction<DragEdit | null>>;
  /** The note being drawn (null = none). */
  setDraft: Dispatch<SetStateAction<NoteInput | null>>;
  setBox: Dispatch<SetStateAction<SelectionBox | null>>;
  commands: NoteCommands;
  clipboard: NoteClipboard;
  /** Length of the next clicked note: the last used one (lastNoteLength.ts), at first one grid step. */
  newNoteLength: () => number;
  /** Plays notes; null while the headphones switch is off. */
  preview: NotePreview | null;
}

/** Position in px from the top-left corner of the element the gesture started on. */
export interface Position {
  x: number;
  y: number;
}

export interface PointerPoint extends Position {
  /** Alt is held: nothing snaps to the grid. */
  free: boolean;
  /** Ctrl or Cmd is held: a drag of notes copies them. */
  copy: boolean;
}

export interface Press extends PointerPoint {
  /** Shift, Ctrl or Cmd: add to the selection. */
  additive: boolean;
  /** Time of the press in ms (Event.timeStamp). */
  time: number;
}

/** The part of a note a press hits. */
export type NoteZone = "start" | "body" | "end";

export interface GridPress extends Press {
  /** The pressed note, or null on empty space. */
  noteId: string | null;
  /** Where the note was pressed: on one of its edge grips or between them. */
  zone: NoteZone;
}

export interface PointerGesture {
  /** What the mouse does now; the note area shows the cursor for it (pianoRoll.css). */
  readonly kind: "select" | "draw" | "move" | "copy" | "resize" | "velocity";
  /** A new pointer position; also called with the release position before end(commit = true). */
  move: (context: EditContext, point: PointerPoint) => void;
  /** The press ended: released (`commit`) or cancelled. Clears the gesture's preview. */
  end: (context: EditContext, commit: boolean) => void;
}

/** Tells a drag from a click: false until the pointer has moved DRAG_THRESHOLD_PX away, then true for good. */
export function dragDetector(start: Position): (point: Position) => boolean {
  let dragging = false;
  return ({ x, y }) => {
    dragging ||= Math.hypot(x - start.x, y - start.y) >= DRAG_THRESHOLD_PX;
    return dragging;
  };
}

/** The grid step at a point of a gesture: null while Alt is held. */
export function gridStep(context: EditContext, point: PointerPoint): GridStep {
  return point.free ? null : context.snapStep;
}

/** Song beat and pitch under a point in note-area px. */
export function beatPitchAt(context: EditContext, { x, y }: Position): [number, number] {
  const pitch = TOP_PITCH - Math.floor(y / context.rowHeight);
  return [context.rangeStart + x / context.pixelsPerBeat, Math.min(TOP_PITCH, Math.max(0, pitch))];
}
