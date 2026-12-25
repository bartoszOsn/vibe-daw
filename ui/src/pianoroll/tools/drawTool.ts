// Adding notes with the mouse. In draw mode a press on empty space shows a note in the pressed grid cell and
// sounds it. Released at once it has the last used length; a drag to the right or left sets the length, which
// is then the last used one. A double click in select mode adds the same note as a click in draw mode (T-172).
import type { NoteInput } from "@vibe-daw/schema";
import { rememberNoteLength } from "../lastNoteLength";
import { type DrawAnchor, drawnSpan, isSameNote, placeNewNote, roundBeats, snapFloor } from "../noteEditing";
import { contentOrigin, notesRange } from "../noteRange";
import { DEFAULT_VELOCITY } from "../notePreview";
import {
  type EditContext,
  type GridPress,
  type PointerGesture,
  beatPitchAt,
  dragDetector,
  gridStep,
} from "./gesture";

/** The grid cell of a press in content beats (with Alt only its position); null outside the clip or loop. */
export function pressedCell(context: EditContext, press: GridPress): (DrawAnchor & { pitch: number }) | null {
  const { clip } = context;
  const [songBeat, pitch] = beatPitchAt(context, press);
  const origin = contentOrigin(clip);
  const range = notesRange(clip);
  if (songBeat < origin + range.start) return null;
  const step = gridStep(context, press);
  const cellStart = step === null ? songBeat : snapFloor(songBeat, step);
  const start = Math.max(range.start, roundBeats(cellStart - origin));
  if (start >= range.end) return null;
  // The cell can begin before the clip; its end stays on the grid line.
  return { pitch, start, end: roundBeats(cellStart + (step ?? 0) - origin) };
}

/** Sends a new note, unless the same note is already there: nobody would see the second one. */
function addNote(context: EditContext, note: NoteInput): void {
  const isSame = (other: NoteInput): boolean => isSameNote(other, note);
  if (context.currentNotes().some(isSame) || context.currentAddedNotes().some(isSame)) return;
  void context.commands.addNotes([note], "add the note");
}

/** Adds a note of the last used length at a press; nothing outside the clip. */
export function addNoteAt(context: EditContext, press: GridPress): void {
  const cell = pressedCell(context, press);
  if (cell === null) return;
  const { pitch } = cell;
  const span = placeNewNote(cell.start, context.newNoteLength(), context.clip);
  addNote(context, { pitch, ...span, velocity: DEFAULT_VELOCITY });
  context.preview?.strike(pitch, DEFAULT_VELOCITY);
}

export function startDraw(context: EditContext, press: GridPress): PointerGesture | null {
  const cell = pressedCell(context, press);
  if (cell === null) return null;
  const { pitch } = cell;
  let note: NoteInput = {
    pitch,
    ...placeNewNote(cell.start, context.newNoteLength(), context.clip),
    velocity: DEFAULT_VELOCITY,
  };
  context.setDraft(note);
  context.preview?.strike(pitch, DEFAULT_VELOCITY);

  const isDrag = dragDetector(press);
  let dragged = false;
  return {
    kind: "draw",
    move(now, point) {
      // Only the distance along the time axis counts: the note stays in the pressed row.
      if (!isDrag({ x: point.x, y: press.y })) return;
      dragged = true;
      const [songBeat] = beatPitchAt(now, point);
      const drawn = drawnSpan(cell, songBeat - contentOrigin(now.clip), now.clip, gridStep(now, point));
      const span = placeNewNote(drawn.start, drawn.length, now.clip);
      if (span.start === note.start && span.length === note.length) return;
      note = { ...note, ...span };
      now.setDraft(note);
    },
    end(now, commit) {
      now.setDraft(null);
      if (!commit) return;
      if (dragged) rememberNoteLength(note.length);
      addNote(now, note);
    },
  };
}
