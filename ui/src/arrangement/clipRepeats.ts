// The repeats of a looped clip as the arrangement draws them (T-219): which ones are in view, where they begin, and
// what one pass of the loop contains. Beats are relative to the clip start unless said otherwise. Repeat k begins at
// k * loop.length - loop.offset, so repeat 0 begins before the clip start when the loop has an offset.
import type { ClipLoop } from "@vibe-daw/schema";
import { createContext } from "react";

/** Repeats narrower than this are not drawn one by one: their content would only be a smear. */
export const MIN_REPEAT_PX = 4;
/** Repeats narrower than this get no marks: these would merge into a band and say nothing. */
export const MIN_MARKED_REPEAT_PX = 16;
/** Rounded beats from the engine: a boundary this close to a clip edge is on it. */
const EDGE_TOLERANCE_BEATS = 1e-4;
/** The drawn range grows in steps of this many px, so scrolling redraws looped clips only once per step. */
const RANGE_STEP_PX = 512;

/** A range of the timeline in beats from the song start. */
export interface BeatRange {
  from: number;
  to: number;
}

/** The part of the timeline that looped clips draw (without a provider: everything). */
export const DrawnRangeContext = createContext<BeatRange>({ from: 0, to: Number.POSITIVE_INFINITY });

/** The visible px of the timeline in whole steps, plus one step on each side for the next scroll. */
export function drawnPixels(scrollLeft: number, viewWidth: number): { fromPx: number; toPx: number } {
  return {
    fromPx: Math.max(0, (Math.floor(scrollLeft / RANGE_STEP_PX) - 1) * RANGE_STEP_PX),
    toPx: (Math.ceil((scrollLeft + viewWidth) / RANGE_STEP_PX) + 1) * RANGE_STEP_PX,
  };
}

/** Numbers of the repeats that lie at least partly in the clip and in `range` (beats from the clip start). */
export function repeatsInRange(loop: ClipLoop, clipLength: number, range: BeatRange): number[] {
  if (!(loop.length > 0)) return [];
  const from = Math.max(0, range.from);
  const to = Math.min(clipLength, range.to);
  if (to <= from) return [];
  const first = Math.floor((from + loop.offset + EDGE_TOLERANCE_BEATS) / loop.length);
  const last = Math.ceil((to + loop.offset - EDGE_TOLERANCE_BEATS) / loop.length) - 1;
  return Array.from({ length: Math.max(0, last - first + 1) }, (_, index) => first + index);
}

/** Where repeat `index` begins, in beats from the clip start. */
export function repeatStart(loop: ClipLoop, index: number): number {
  return index * loop.length - loop.offset;
}

/** Numbers of the repeats in `range` that begin inside the clip, not on its edges: these get a mark. */
export function markedRepeats(loop: ClipLoop, clipLength: number, range: BeatRange): number[] {
  return repeatsInRange(loop, clipLength, range).filter((index) => {
    const start = repeatStart(loop, index);
    return start > EDGE_TOLERANCE_BEATS && start < clipLength - EDGE_TOLERANCE_BEATS;
  });
}

/**
 * The notes of one pass, with starts from the loop start. Notes are cut at both ends of the loop, as the engine plays
 * them: a note that begins before the loop and reaches into it sounds from the loop start.
 */
export function notesInLoop<T extends { start: number; length: number }>(
  notes: readonly T[],
  loop: ClipLoop,
): T[] {
  return notes.flatMap((note) => {
    const start = Math.max(0, note.start - loop.start);
    const end = Math.min(loop.length, note.start + note.length - loop.start);
    return end - start > EDGE_TOLERANCE_BEATS ? [{ ...note, start, length: end - start }] : [];
  });
}
