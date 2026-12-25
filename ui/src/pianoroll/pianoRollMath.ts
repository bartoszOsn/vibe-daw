// Pure helpers for the piano roll (T-030): note names, the shown beat range and the view (zoom, scroll)
// on opening a clip. Bar/beat maths comes from ../arrangement/timeline.ts (ADR-041).
//
// Note names: MIDI 60 = C4 (middle C), as in the command schema (Note.pitch), so MIDI 0 = C-1 and
// MIDI 127 = G9. Sharps only (C#, not Db).
import type { Clip, Note, TimeSignature } from "@vibe-daw/schema";
import { beatsPerBar, clampZoom } from "../arrangement/timeline";
import { contentOrigin, notesRange } from "./noteRange";

export const PITCH_COUNT = 128;
export const TOP_PITCH = PITCH_COUNT - 1;

const NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"] as const;

/** Name of a MIDI note, e.g. 60 -> "C4", 61 -> "C#4", 0 -> "C-1". */
export function noteName(pitch: number): string {
  return `${NAMES[pitch % 12] ?? "?"}${String(Math.floor(pitch / 12) - 1)}`;
}

export function isBlackKey(pitch: number): boolean {
  return [1, 3, 6, 8, 10].includes(pitch % 12);
}

/** Vertical zoom: height of one pitch row in CSS px (whole pixels, so rows and keys stay crisp). */
export const rowHeightLimits = { min: 6, max: 32, initial: 12 } as const;
/** Factor of one vertical zoom step (Alt+wheel notch or button). */
export const ROW_ZOOM_STEP = 1.25;

export function clampRowHeight(rowHeight: number): number {
  return Math.min(rowHeightLimits.max, Math.max(rowHeightLimits.min, Math.round(rowHeight)));
}

/** One vertical zoom step in (`direction` 1) or out (-1); always changes by at least one pixel. */
export function stepRowHeight(rowHeight: number, direction: 1 | -1): number {
  const scaled = direction > 0 ? rowHeight * ROW_ZOOM_STEP : rowHeight / ROW_ZOOM_STEP;
  const rounded = Math.round(scaled);
  return clampRowHeight(rounded === rowHeight ? rowHeight + direction : rounded);
}

/** Top edge (px from the top of the note area) of a pitch's row. Row 0 is the highest pitch (127). */
export function pitchTop(pitch: number, rowHeight: number): number {
  return (TOP_PITCH - pitch) * rowHeight;
}

export interface BeatRange {
  /** First shown song beat: the bar line at or before the content. */
  start: number;
  /** End of the content in song beats, rounded up to a bar line. */
  end: number;
}

/**
 * Song beats the piano roll shows for a clip: whole bars around the clip and all its notes. For a looped clip whole
 * bars around the loop, with `withOutside` also around the notes that lie outside it.
 */
export function clipBeatRange(
  clip: Clip,
  notes: readonly Note[],
  signature: TimeSignature,
  withOutside = false,
): BeatRange {
  const bar = beatsPerBar(signature);
  const origin = contentOrigin(clip);
  let { start: first, end } = notesRange(clip);
  if (clip.loop === undefined || withOutside) {
    for (const note of notes) {
      first = Math.min(first, note.start);
      end = Math.max(end, note.start + note.length);
    }
  }
  first += origin;
  end += origin;
  const start = Math.floor(first / bar + 1e-9) * bar;
  return { start, end: Math.max(start + bar, Math.ceil(end / bar - 1e-9) * bar) };
}

export interface PitchSpan {
  low: number;
  high: number;
}

/** Lowest and highest pitch of the notes, or null for no notes. */
export function pitchSpan(notes: readonly Note[]): PitchSpan | null {
  if (notes.length === 0) return null;
  let low = TOP_PITCH;
  let high = 0;
  for (const note of notes) {
    low = Math.min(low, note.pitch);
    high = Math.max(high, note.pitch);
  }
  return { low, high };
}

/** Pitch centred in the view for a clip without notes (between C3 and C5). */
export const DEFAULT_CENTER_PITCH = 60;

/**
 * Vertical scroll offset that shows the notes' pitch range: centred if it fits in `viewHeight`, otherwise
 * with the highest note one row below the top edge.
 */
export function initialScrollTop(span: PitchSpan | null, rowHeight: number, viewHeight: number): number {
  const contentHeight = PITCH_COUNT * rowHeight;
  const maxScroll = Math.max(0, contentHeight - viewHeight);
  let top: number;
  if (span === null) {
    top = pitchTop(DEFAULT_CENTER_PITCH, rowHeight) + rowHeight / 2 - viewHeight / 2;
  } else {
    const spanTop = pitchTop(span.high, rowHeight);
    const spanHeight = (span.high - span.low + 1) * rowHeight;
    top = spanHeight <= viewHeight ? spanTop + spanHeight / 2 - viewHeight / 2 : spanTop - rowHeight;
  }
  return Math.round(Math.min(maxScroll, Math.max(0, top)));
}

/** Horizontal zoom on opening a clip: the clip's bars fill the visible width (within the zoom limits). */
export function fitPixelsPerBeat(range: BeatRange, viewWidth: number): number {
  return clampZoom(viewWidth / Math.max(1e-9, range.end - range.start));
}

/** Horizontal scroll offset on opening: 0, or one beat before the first note if that is out of view. */
export function initialScrollLeft(
  clip: Clip,
  notes: readonly Note[],
  range: BeatRange,
  pixelsPerBeat: number,
  viewWidth: number,
): number {
  if (notes.length === 0) return 0;
  const first = notes.reduce((earliest, note) => Math.min(earliest, note.start), Infinity);
  const firstX = (contentOrigin(clip) + first - range.start) * pixelsPerBeat;
  return firstX < viewWidth * 0.75 ? 0 : Math.max(0, Math.round(firstX - pixelsPerBeat));
}
