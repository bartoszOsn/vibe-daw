// Copied notes (T-173) and where their copies go. The clipboard is the app's own and not the system's: reading that
// one can open a permission question in WebView2. It is one for all clips and is forgotten when the app is closed.
import type { Clip, Note, NoteInput } from "@vibe-daw/schema";
import { contentBeatAt } from "../arrangement/clipLoop";
import { BEAT_TOLERANCE, contentOrigin, notesRange } from "./noteRange";
import { copyOfNote, placeNote, roundBeats, snapFloor, snapNearest } from "./noteEditing";

export interface CopiedNotes {
  /** Starts count from the first note. */
  notes: readonly NoteInput[];
  /** From the first start to the last end, in beats. */
  span: number;
}

let copied: CopiedNotes | null = null;

export const copiedNotes = (): CopiedNotes | null => copied;

export function rememberCopiedNotes(notes: CopiedNotes): void {
  copied = notes;
}

/** From the first start to the last end of `notes`, in beats. */
export function spanOf(notes: readonly NoteInput[]): number {
  const first = Math.min(...notes.map((note) => note.start));
  return roundBeats(Math.max(...notes.map((note) => note.start + note.length)) - first);
}

/** `notes` as clipboard content, or null for no notes. */
export function copyNotes(notes: readonly Note[]): CopiedNotes | null {
  if (notes.length === 0) return null;
  const first = Math.min(...notes.map((note) => note.start));
  return {
    notes: notes.map((note) => ({ ...copyOfNote(note), start: roundBeats(note.start - first) })),
    span: spanOf(notes),
  };
}

/** Distance from a group of notes to its next copy: its length, rounded up to whole grid steps. */
export function repeatDistance(span: number, step: number): number {
  return Math.max(1, Math.ceil(span / step - 1e-6)) * step;
}

/**
 * The notes moved by `beats`, and how many of them were left out because they would start outside the range of the
 * clip's notes (notesRange).
 */
export function placeCopies(
  notes: readonly NoteInput[],
  beats: number,
  clip: Clip,
): { placed: NoteInput[]; leftOut: number } {
  const { start, end } = notesRange(clip);
  const placed = notes
    .map((note) => ({ ...note, ...placeNote(note.start + beats, note.length, clip) }))
    .filter((note) => note.start >= start && note.start < end - BEAT_TOLERANCE);
  return { placed, leftOut: notes.length - placed.length };
}

/**
 * The grid line nearest to the playhead, in content beats. The start of the clip or loop if the playhead is
 * not in the clip.
 */
export function pasteBeatAtPlayhead(clip: Clip, playhead: number | null, step: number): number {
  const { start, end } = notesRange(clip);
  const beat = playhead === null ? null : contentBeatAt(clip, playhead);
  if (beat === null) return start;
  const origin = contentOrigin(clip);
  const nearest = snapNearest(origin + beat, step) - origin;
  const inside = nearest < end - BEAT_TOLERANCE ? nearest : snapFloor(origin + beat, step) - origin;
  return Math.max(start, roundBeats(inside));
}
