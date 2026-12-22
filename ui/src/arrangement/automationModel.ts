// Automation lane maths (T-078): where a point value sits in the lane, the value under the pointer, and
// the automation.setPoints request for each breakpoint gesture (and for each live call of one, T-102).
// Values are in the target's unit (ADR-086): dB -100..6 for volume and sends, -1..1 for pan, normalized
// 0..1 for device parameters.
//
// The vertical axis is the one the engine interpolates on, so a straight segment between two points is
// drawn exactly as it plays: Tracktion's fader position e^((dB - 6) / 20) for volume and send levels
// (AutomationLane schema), linear for pan and device parameters (normalized).
import type { AutomationPoint, AutomationPointInput, AutomationSetPointsParams } from "@vibe-daw/schema";

export type AutomationTargetKind = "volume" | "pan" | "send" | "deviceParameter";

/** Kind of a target id ("volume", "pan", "send:<id>", "device:<deviceId>:<parameterId>"). */
export function targetKind(target: string): AutomationTargetKind {
  if (target === "pan") return "pan";
  if (target.startsWith("send:")) return "send";
  if (target.startsWith("device:")) return "deviceParameter";
  return "volume";
}

const DB_MIN = -100;
const DB_MAX = 6;
/** Tracktion's fader law: position = e^((dB - 6) / 20); -100 dB (= -inf) is position 0. */
const DB_PER_NEPER = 20;

const clamp = (value: number, min: number, max: number): number => Math.min(max, Math.max(min, value));

/** Position of `value` in the lane, 0 (bottom) .. 1 (top). */
export function valueToLevel(kind: AutomationTargetKind, value: number): number {
  switch (kind) {
    case "volume":
    case "send":
      return value <= DB_MIN ? 0 : clamp(Math.exp((Math.min(value, DB_MAX) - DB_MAX) / DB_PER_NEPER), 0, 1);
    case "pan":
      return clamp((value + 1) / 2, 0, 1);
    case "deviceParameter":
      return clamp(value, 0, 1);
  }
}

/** Value at lane position `level` (0 bottom .. 1 top), rounded to what a gesture sends. */
export function levelToValue(kind: AutomationTargetKind, level: number): number {
  const position = clamp(level, 0, 1);
  switch (kind) {
    case "volume":
    case "send": {
      if (position <= valueToLevel(kind, DB_MIN + 0.01)) return DB_MIN;
      const db = DB_PER_NEPER * Math.log(position) + DB_MAX;
      return clamp(Math.round(db * 100) / 100, DB_MIN, DB_MAX);
    }
    case "pan":
      return clamp(Math.round((position * 2 - 1) * 1000) / 1000, -1, 1);
    case "deviceParameter":
      return Math.round(position * 10000) / 10000;
  }
}

/** Text shown for a point value (tooltips, accessible names). */
export function formatAutomationValue(kind: AutomationTargetKind, value: number): string {
  switch (kind) {
    case "volume":
    case "send":
      return value <= DB_MIN ? "-inf dB" : `${value.toFixed(1)} dB`;
    case "pan": {
      const amount = Math.round(Math.abs(value) * 50);
      return amount === 0 ? "C" : `${String(amount)}${value < 0 ? "L" : "R"}`;
    }
    case "deviceParameter":
      return `${String(Math.round(value * 100))} %`;
  }
}

/** A breakpoint edit: the lane to show at once (preview) and the one setPoints call that makes it. */
export interface AutomationEdit {
  points: AutomationPoint[];
  request: Pick<AutomationSetPointsParams, "points" | "start" | "end">;
}

const input = (point: AutomationPoint): AutomationPointInput => ({
  beat: point.beat,
  value: point.value,
  curve: point.curve,
});

/** Index at which a new point at `beat` goes (after the points at the same beat). */
export function insertionIndex(points: readonly AutomationPoint[], beat: number): number {
  const index = points.findIndex((point) => point.beat > beat);
  return index < 0 ? points.length : index;
}

/**
 * Beat range a point may be dragged to without passing its neighbours. It may reach a neighbour's beat:
 * the neighbour is kept and the two make a jump (movePoint for an existing point, insertPoint for a new
 * one). `index` is the point's index in `points`; for a new point it is its insertion index, so the
 * neighbours are the points around it.
 */
export function dragLimits(
  points: readonly AutomationPoint[],
  index: number,
  isNew: boolean,
): { min: number; max: number } {
  const before = points[index - 1];
  const after = isNew ? points[index] : points[index + 1];
  return { min: before?.beat ?? 0, max: after?.beat ?? Number.POSITIVE_INFINITY };
}

/**
 * Adds a point at `beat`. Only that beat is rewritten: points already there are replaced (a click on a
 * grid line that holds a point sets that point's value), every other point is kept.
 */
export function addPoint(points: readonly AutomationPoint[], beat: number, value: number): AutomationEdit {
  const added: AutomationPoint = { beat, value, curve: 0 };
  const kept = points.filter((point) => point.beat !== beat);
  const next = [...kept];
  next.splice(insertionIndex(kept, beat), 0, added);
  return { points: next, request: { points: [input(added)], start: beat, end: beat } };
}

/**
 * Inserts a new point at index `index` (the caller keeps `beat` within dragLimits(points, index, true)),
 * keeping every existing point: a new point dragged onto a neighbour's beat makes a jump with it, as a
 * moved point does. Only that beat is rewritten; the points already there are sent back unchanged, in order.
 */
export function insertPoint(
  points: readonly AutomationPoint[],
  index: number,
  beat: number,
  value: number,
): AutomationEdit {
  const next = [...points];
  next.splice(index, 0, { beat, value, curve: 0 });
  const replaced = next.filter((point) => point.beat === beat).map(input);
  return { points: next, request: { points: replaced, start: beat, end: beat } };
}

/**
 * Moves point `index` to `beat` / `value` (the caller keeps `beat` within dragLimits). The request rewrites
 * only the beats between the old and the new position, which hold just the moved point and neighbours
 * sitting exactly on the range's ends; those are sent back unchanged, in their order.
 */
export function movePoint(
  points: readonly AutomationPoint[],
  index: number,
  beat: number,
  value: number,
): AutomationEdit {
  const old = points[index];
  if (old === undefined) return { points: [...points], request: { points: [] } };
  const moved: AutomationPoint = { ...old, beat, value };
  const next = points.map((point, i) => (i === index ? moved : point));
  const start = Math.min(old.beat, beat);
  const end = Math.max(old.beat, beat);
  const replaced = next.filter((point) => point.beat >= start && point.beat <= end).map(input);
  return { points: next, request: { points: replaced, start, end } };
}

/** Deletes point `index`; other points at the same beat (a jump) are kept. */
export function deletePoint(points: readonly AutomationPoint[], index: number): AutomationEdit {
  const old = points[index];
  if (old === undefined) return { points: [...points], request: { points: [] } };
  const next = points.filter((_, i) => i !== index);
  const replaced = next.filter((point) => point.beat === old.beat).map(input);
  return { points: next, request: { points: replaced, start: old.beat, end: old.beat } };
}

/** Beats a breakpoint gesture has rewritten so far (T-102), inclusive. */
export interface BeatRange {
  start: number;
  end: number;
}

/** `range` widened to cover what `edit`'s request rewrites (an edit without a range rewrites nothing). */
export function widenRange(range: BeatRange, edit: AutomationEdit): BeatRange {
  const { start, end } = edit.request;
  if (start === undefined || end === undefined) return range;
  return { start: Math.min(range.start, start), end: Math.max(range.end, end) };
}

/**
 * The request of one call of a live breakpoint gesture (T-102): rewrites the whole `range` the gesture has
 * touched so far with the points of `points` (the lane the call should leave) inside it. Each edit changes
 * the lane only inside its own request range, so whatever the gesture's earlier calls left in the engine
 * (all inside `range`) is replaced, and the lane ends up as `points` even if calls in between were dropped.
 */
export function gestureRequest(
  points: readonly AutomationPoint[],
  range: BeatRange,
): AutomationEdit["request"] {
  return {
    points: points.filter((point) => point.beat >= range.start && point.beat <= range.end).map(input),
    start: range.start,
    end: range.end,
  };
}

/**
 * SVG path of the automation line in a `width` x 100 box (y 0 = top): flat from the song start to the
 * first point, straight segments between points, flat after the last point. Empty without points.
 */
export function automationPath(
  kind: AutomationTargetKind,
  points: readonly AutomationPoint[],
  pixelsPerBeat: number,
  width: number,
): string {
  const first = points[0];
  if (first === undefined) return "";
  const y = (point: AutomationPoint): string => String((1 - valueToLevel(kind, point.value)) * 100);
  let path = `M0 ${y(first)}`;
  for (const point of points) path += `L${String(point.beat * pixelsPerBeat)} ${y(point)}`;
  const lastX = (points[points.length - 1]?.beat ?? 0) * pixelsPerBeat;
  return `${path}H${String(Math.max(width, lastX))}`;
}
