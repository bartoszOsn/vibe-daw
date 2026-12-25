// The grid of the piano roll: the choices of the grid list (T-173), the distances between the grid lines at a zoom
// level, and the step that drawing, snapping, arrow keys and quantize use.
//
// The lines of a chosen grid are the multiples of its step from the song start, as in notes.quantize. They do not
// start again at bar lines, so in 3/4 or 7/8 a bar line can lie between two of them.
import type { TimeSignature } from "@vibe-daw/schema";
import { beatsPerTick, gridSpacing } from "../arrangement/timeline";

/** Smallest distance between two of the finest grid lines. */
const MIN_FINE_LINE_PX = 8;

/** "adaptive" follows the zoom; "1/8" is a note value and "1/8T" its triplet. */
export type GridChoice = "adaptive" | `1/${number}` | `1/${number}T`;

interface GridOption {
  choice: GridChoice;
  label: string;
  /** Beats between two lines; null if it depends on the zoom. */
  step: number | null;
}

export const gridOptions: readonly GridOption[] = [
  { choice: "adaptive", label: "Adaptive", step: null },
  ...[1, 2, 4, 8, 16, 32].flatMap((value): GridOption[] => [
    { choice: `1/${value}`, label: `1/${String(value)}`, step: 4 / value },
    { choice: `1/${value}T`, label: `1/${String(value)} triplet`, step: 8 / (3 * value) },
  ]),
];

export interface NoteGrid {
  /**
   * Distances between bar lines (or groups of bars), beat lines and the finest lines, in px. With a grid that the
   * beats do not lie on, there are no beat lines and the finest lines take their place (minorPx = finePx).
   */
  majorPx: number;
  minorPx: number;
  finePx: number;
  /** Grid step in beats. All fine lines lie on it; zoomed out, not every step has a line. */
  snapStep: number;
}

export function noteGrid(signature: TimeSignature, pixelsPerBeat: number, choice: GridChoice): NoteGrid {
  const { majorPx, minorPx } = gridSpacing(signature, pixelsPerBeat);
  const tick = beatsPerTick(signature);
  const step = gridOptions.find((option) => option.choice === choice)?.step ?? null;
  if (step === null) {
    const sixteenthPx = (tick / 4) * pixelsPerBeat;
    const finePx = sixteenthPx >= MIN_FINE_LINE_PX ? sixteenthPx : minorPx;
    return { majorPx, minorPx, finePx, snapStep: finePx / pixelsPerBeat };
  }
  // Too dense lines are thinned out: triplets first to every third one, which is a straight note value.
  let finePx = step * pixelsPerBeat;
  if (choice.endsWith("T") && finePx < MIN_FINE_LINE_PX) finePx *= 3;
  while (finePx < MIN_FINE_LINE_PX) finePx *= 2;
  // Beat lines only where notes snap to them.
  const steps = tick / step;
  const beatsAreOnGrid = Math.abs(steps - Math.round(steps)) < 1e-9 && steps > 0.5;
  return { majorPx, minorPx: beatsAreOnGrid ? minorPx : finePx, finePx, snapStep: step };
}
