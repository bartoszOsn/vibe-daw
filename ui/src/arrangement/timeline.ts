// Timeline maths for the arrangement view. Positions are in beats; a beat is always a quarter note
// (ADR-030), so a bar lasts numerator * 4 / denominator beats (4/4 = 4, 3/4 = 3, 6/8 = 3) and is divided
// into `numerator` ticks of one denominator note each. Pixels are CSS px from the song start (beat 0).
import type { TimeSignature } from "@vibe-daw/schema";

/** Horizontal zoom in CSS px per beat. One zoom step (a wheel notch, + or -) doubles or halves it. */
export const zoomLimits = { min: 1, max: 256, initial: 16 } as const;

/** Bars appended after the last clip so there is always room to the right. */
const TRAILING_BARS = 8;
/** The timeline width grows in chunks of this many bars, so it does not change on every scroll event. */
const WIDTH_CHUNK_BARS = 16;
/** Smallest distance between two bar labels on the ruler. */
const MIN_BAR_LABEL_PX = 40;
/** Smallest distance between two labelled ticks ("bar.tick") on the ruler. */
const MIN_TICK_LABEL_PX = 48;
/** Smallest distance between two drawn tick or grid lines. */
const MIN_LINE_PX = 8;

export function clampZoom(pixelsPerBeat: number): number {
  return Math.min(zoomLimits.max, Math.max(zoomLimits.min, pixelsPerBeat));
}

/** Length of one bar in beats (quarter notes). */
export function beatsPerBar(signature: TimeSignature): number {
  return (signature.numerator * 4) / signature.denominator;
}

/** Length of one tick (the denominator's note value) in beats. */
export function beatsPerTick(signature: TimeSignature): number {
  return 4 / signature.denominator;
}

/**
 * Scroll offset that keeps the beat under `anchorX` (px from the left edge of the visible timeline) at the
 * same place when the zoom changes from `oldPixelsPerBeat` to `newPixelsPerBeat`.
 */
export function anchoredScrollLeft(
  anchorX: number,
  scrollLeft: number,
  oldPixelsPerBeat: number,
  newPixelsPerBeat: number,
): number {
  const anchorBeat = (scrollLeft + anchorX) / oldPixelsPerBeat;
  return Math.max(0, anchorBeat * newPixelsPerBeat - anchorX);
}

/**
 * Timeline length in beats: the song plus some empty bars, and at least the visible range plus one more
 * screen, rounded up to whole chunks of bars.
 */
export function timelineBeats(
  songEndBeats: number,
  signature: TimeSignature,
  pixelsPerBeat: number,
  scrollLeft: number,
  viewWidth: number,
): number {
  const bar = beatsPerBar(signature);
  const needed = Math.max(songEndBeats + TRAILING_BARS * bar, (scrollLeft + 2 * viewWidth) / pixelsPerBeat);
  const chunk = WIDTH_CHUNK_BARS * bar;
  return Math.max(1, Math.ceil(needed / chunk)) * chunk;
}

/** Smallest power of two `n` such that `n * unitPx >= minPx`. */
function powerOfTwoStep(unitPx: number, minPx: number): number {
  let step = 1;
  while (step * unitPx < minPx) step *= 2;
  return step;
}

export interface GridSpacing {
  /** Distance between strong grid lines (bars, or groups of bars when zoomed out) in px. */
  majorPx: number;
  /** Distance between weak grid lines (ticks, or the major distance when they would be too dense) in px. */
  minorPx: number;
}

export function gridSpacing(signature: TimeSignature, pixelsPerBeat: number): GridSpacing {
  const barPx = beatsPerBar(signature) * pixelsPerBeat;
  const majorPx = barPx * powerOfTwoStep(barPx, MIN_LINE_PX);
  const tickPx = beatsPerTick(signature) * pixelsPerBeat;
  return { majorPx, minorPx: tickPx >= MIN_LINE_PX ? tickPx : majorPx };
}

export interface RulerMark {
  /** 1-based bar number. */
  bar: number;
  /** 1-based tick within the bar (1 = the bar line itself). */
  tick: number;
  /** Position in beats from the song start. */
  beat: number;
  /** Text shown at the mark ("2" for a bar, "2.3" for a tick), or empty for an unlabelled tick line. */
  label: string;
}

/**
 * Ruler marks between `fromPx` and `toPx` (timeline px): bar lines (every bar, or every 2/4/8... bars when
 * zoomed out so labels do not collide) and, when zoomed in far enough, tick lines inside each bar.
 */
export function rulerMarks(
  signature: TimeSignature,
  pixelsPerBeat: number,
  fromPx: number,
  toPx: number,
): RulerMark[] {
  const bar = beatsPerBar(signature);
  const tick = beatsPerTick(signature);
  const barPx = bar * pixelsPerBeat;
  const tickPx = tick * pixelsPerBeat;
  const barStep = powerOfTwoStep(barPx, MIN_BAR_LABEL_PX);
  const showTicks = barStep === 1 && tickPx >= MIN_LINE_PX;
  const labelTicks = showTicks && tickPx >= MIN_TICK_LABEL_PX;

  const marks: RulerMark[] = [];
  const firstBar = Math.max(0, Math.floor(fromPx / barPx / barStep) * barStep);
  const lastBar = Math.ceil(toPx / barPx);
  for (let index = firstBar; index <= lastBar; index += barStep) {
    const barBeat = index * bar;
    marks.push({ bar: index + 1, tick: 1, beat: barBeat, label: String(index + 1) });
    if (!showTicks) continue;
    for (let t = 1; t < signature.numerator; t++) {
      marks.push({
        bar: index + 1,
        tick: t + 1,
        beat: barBeat + t * tick,
        label: labelTicks ? `${String(index + 1)}.${String(t + 1)}` : "",
      });
    }
  }
  return marks;
}

/** Position in seconds of a beat at a constant tempo, formatted as m:ss.mmm. */
export function formatSeconds(beat: number, tempoBpm: number): string {
  const seconds = (beat * 60) / tempoBpm;
  const minutes = Math.floor(seconds / 60);
  const rest = seconds - minutes * 60;
  return `${String(minutes)}:${rest.toFixed(3).padStart(6, "0")}`;
}

/**
 * Snap step in beats for mouse edits on the timeline (ruler clicks, loop brace): the finest grid line
 * drawn at this zoom, i.e. one tick when ticks are visible, else one bar or a group of bars.
 */
export function snapStepBeats(signature: TimeSignature, pixelsPerBeat: number): number {
  return gridSpacing(signature, pixelsPerBeat).minorPx / pixelsPerBeat;
}

/** `beat` rounded to the nearest multiple of `step` (never negative). */
export function snapBeat(beat: number, step: number): number {
  if (step <= 0) return Math.max(0, beat);
  return Math.max(0, Math.round(beat / step) * step);
}

/** Finest snap step for clip edits: a sixteenth note. */
export const MIN_EDIT_SNAP_BEATS = 0.25;

/**
 * Snap step in beats for clip edits (move, resize, create, split position): the timeline snap step
 * (snapStepBeats), halved while the halves are still at least MIN_LINE_PX apart, down to a sixteenth note
 * (an adaptive grid like Ableton's). E.g. 4/4 at 16 px/beat snaps to 1/8 notes, from 32 px/beat to 1/16.
 */
export function editSnapStepBeats(signature: TimeSignature, pixelsPerBeat: number): number {
  let step = snapStepBeats(signature, pixelsPerBeat);
  while (step / 2 >= MIN_EDIT_SNAP_BEATS && (step / 2) * pixelsPerBeat >= MIN_LINE_PX) step /= 2;
  return step;
}
