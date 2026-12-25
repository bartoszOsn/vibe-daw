// The range of the notes that every part of the piano roll uses: what the open clip plays, and where it is shown.
// Without a loop that is the clip. A looped clip looks like a clip that is only as long as its loop (T-220).
//
// Note starts are content beats: they count from the clip start, in a looped clip from the start of its content.
// Shown song beat = contentOrigin(clip) + content beat.
import type { Note } from "@vibe-daw/schema";
import type { ClipSpan } from "../arrangement/clipLoop";

/** Beats closer than this are the same position; far below one audio sample. */
export const BEAT_TOLERANCE = 1e-6;

/** Content beats. */
export interface NotesRange {
  start: number;
  /** Notes start before it. The engine refuses later starts in a looped clip. */
  end: number;
}

export function notesRange({ length, loop }: ClipSpan): NotesRange {
  return loop === undefined
    ? { start: 0, end: length }
    : { start: loop.start, end: loop.start + loop.length };
}

/**
 * The song beat at which content beat 0 is shown. In a looped clip the loop is shown where its first repeat lies in
 * the song, also when the clip starts in the middle of that one, so the grid is the one the notes are heard on. If
 * the first repeat would begin before the song, it is the next one.
 */
export function contentOrigin({ start, loop }: ClipSpan): number {
  if (loop === undefined) return start;
  const first = start - loop.offset;
  const skipped = first < -BEAT_TOLERANCE ? Math.ceil(-first / loop.length - BEAT_TOLERANCE) : 0;
  return first + skipped * loop.length - loop.start;
}

/** True for notes that sound in a range, also those that begin before it and last into it. */
export function isInRange(note: Pick<Note, "start" | "length">, { start, end }: NotesRange): boolean {
  return note.start < end - BEAT_TOLERANCE && note.start + note.length > start + BEAT_TOLERANCE;
}
