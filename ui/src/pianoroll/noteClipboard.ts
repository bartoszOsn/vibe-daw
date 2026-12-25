// Copied notes (T-173) and where their copies go. The clipboard is the app's own and not the system's: reading that
// one can open a permission question in WebView2. It is one for all clips and is forgotten when the app is closed.
import type { Clip, Note, NoteInput } from "@vibe-daw/schema";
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

/** `notes` as clipboard content, or null for no notes. */
export function copyNotes(notes: readonly Note[]): CopiedNotes | null {
  if (notes.length === 0) return null;
  const first = Math.min(...notes.map((note) => note.start));
  const end = Math.max(...notes.map((note) => note.start + note.length));
  return {
    notes: notes.map((note) => ({ ...copyOfNote(note), start: roundBeats(note.start - first) })),
    span: roundBeats(end - first),
  };
}

/** Distance from a group of notes to its next copy: its length, rounded up to whole grid steps. */
export function repeatDistance(span: number, step: number): number {
  return Math.max(1, Math.ceil(span / step - 1e-6)) * step;
}

/** Where the notes of a clip that can be heard end, as the engine sees it (it refuses later note starts). */
export function notesEnd(clip: Clip): number {
  return clip.loop === undefined ? clip.length : clip.loop.start + clip.loop.length;
}

/** The notes moved by `beats`, and how many of them were left out because they would start after the clip end. */
export function placeCopies(
  notes: readonly NoteInput[],
  beats: number,
  clip: Clip,
): { placed: NoteInput[]; leftOut: number } {
  const placed = notes
    .map((note) => ({ ...note, ...placeNote(note.start + beats, note.length, clip) }))
    .filter((note) => note.start < notesEnd(clip) - 1e-6);
  return { placed, leftOut: notes.length - placed.length };
}

/**
 * The grid line nearest to the playhead, in beats from the clip start (in a looped clip: of its content). The clip
 * start if the playhead is not in the clip.
 */
export function pasteBeatAtPlayhead(clip: Clip, playhead: number | null, step: number): number {
  if (playhead === null || playhead < clip.start || playhead >= clip.start + clip.length) return 0;
  const { loop } = clip;
  const beat =
    loop === undefined
      ? playhead - clip.start
      : loop.start + ((playhead - clip.start + loop.offset) % loop.length);
  const nearest = snapNearest(clip.start + beat, step) - clip.start;
  const inside = nearest < notesEnd(clip) - 1e-6 ? nearest : snapFloor(clip.start + beat, step) - clip.start;
  return Math.max(0, roundBeats(inside));
}
