// The grid of the piano roll at a zoom level: distances between the grid lines, and the step that drawing,
// snapping, arrow keys and quantize use.
import type { TimeSignature } from "@vibe-daw/schema";
import { beatsPerTick, gridSpacing } from "../arrangement/timeline";

/** Smallest distance between two sixteenth-note grid lines. */
const MIN_FINE_LINE_PX = 8;

export interface NoteGrid {
  /** Distances between bar lines (or groups of bars), beat lines and the finest lines, in px. */
  majorPx: number;
  minorPx: number;
  finePx: number;
  /** Grid step in beats: the finest grid line drawn at this zoom. */
  snapStep: number;
}

export function noteGrid(signature: TimeSignature, pixelsPerBeat: number): NoteGrid {
  const { majorPx, minorPx } = gridSpacing(signature, pixelsPerBeat);
  const sixteenthPx = (beatsPerTick(signature) / 4) * pixelsPerBeat;
  const finePx = sixteenthPx >= MIN_FINE_LINE_PX ? sixteenthPx : minorPx;
  return { majorPx, minorPx, finePx, snapStep: finePx / pixelsPerBeat };
}
