// T-078 automation lane maths: value <-> lane position per target kind and the automation.setPoints request
// each breakpoint gesture sends (one command per gesture, only the touched beats rewritten); T-102: the
// requests of the live calls of a gesture (the whole touched range each).
import type { AutomationPoint } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import {
  addPoint,
  automationPath,
  deletePoint,
  dragLimits,
  gestureRequest,
  insertionIndex,
  insertPoint,
  levelToValue,
  movePoint,
  targetKind,
  valueToLevel,
  widenRange,
  type AutomationEdit,
  type BeatRange,
} from "../src/arrangement/automationModel";
import { FETCH_BACKOFF_MAX_MS, FETCH_BACKOFF_MS, FetchBackoff } from "../src/arrangement/useAutomation";

const p = (beat: number, value: number, curve = 0): AutomationPoint => ({ beat, value, curve });

describe("T-078 automation model", () => {
  it("maps target ids to kinds", () => {
    expect(targetKind("volume")).toBe("volume");
    expect(targetKind("pan")).toBe("pan");
    expect(targetKind("send:12")).toBe("send");
    expect(targetKind("device:4:level")).toBe("deviceParameter");
  });

  it("uses Tracktion's fader law for dB targets so straight segments draw as they play", () => {
    expect(valueToLevel("volume", 6)).toBe(1);
    expect(valueToLevel("volume", -100)).toBe(0);
    expect(valueToLevel("volume", 0)).toBeCloseTo(Math.exp(-6 / 20), 9);
    for (const db of [-60, -24, -6, 0, 3]) {
      expect(levelToValue("volume", valueToLevel("volume", db))).toBeCloseTo(db, 2);
    }
    expect(levelToValue("send", 0)).toBe(-100);
  });

  it("maps pan and device parameters linearly", () => {
    expect(valueToLevel("pan", -1)).toBe(0);
    expect(valueToLevel("pan", 0)).toBe(0.5);
    expect(levelToValue("pan", 0.75)).toBe(0.5);
    expect(levelToValue("deviceParameter", 0.123456)).toBe(0.1235);
    expect(levelToValue("deviceParameter", 2)).toBe(1);
  });

  it("adds a point by rewriting only its beat", () => {
    const edit = addPoint([p(0, -10), p(8, 0)], 4, -3);
    expect(edit.points.map((point) => point.beat)).toEqual([0, 4, 8]);
    expect(edit.request).toEqual({ points: [{ beat: 4, value: -3, curve: 0 }], start: 4, end: 4 });
  });

  it("moves a point by rewriting the beats between its old and new position", () => {
    const points = [p(0, -10), p(4, -3, 0.5), p(8, 0)];
    const edit = movePoint(points, 1, 6, -1);
    expect(edit.points).toEqual([p(0, -10), p(6, -1, 0.5), p(8, 0)]);
    expect(edit.request).toEqual({ points: [{ beat: 6, value: -1, curve: 0.5 }], start: 4, end: 6 });
    // Reaching a neighbour's beat keeps the neighbour (sent back unchanged): a jump.
    expect(movePoint(points, 1, 8, -1).request.points).toEqual([
      { beat: 8, value: -1, curve: 0.5 },
      { beat: 8, value: 0, curve: 0 },
    ]);
  });

  it("deletes one point and keeps the others at its beat", () => {
    const points = [p(0, -10), p(4, -3), p(4, 0)];
    const edit = deletePoint(points, 1);
    expect(edit.points).toEqual([p(0, -10), p(4, 0)]);
    expect(edit.request).toEqual({ points: [{ beat: 4, value: 0, curve: 0 }], start: 4, end: 4 });
    expect(deletePoint([p(2, 0)], 0).request).toEqual({ points: [], start: 2, end: 2 });
  });

  it("keeps a dragged point between its neighbours", () => {
    const points = [p(0, 0), p(4, 0), p(8, 0)];
    expect(dragLimits(points, 1, false)).toEqual({ min: 0, max: 8 });
    expect(dragLimits(points, 0, false)).toEqual({ min: 0, max: 4 });
    expect(dragLimits(points, 3, true)).toEqual({ min: 8, max: Number.POSITIVE_INFINITY });
  });

  it("T-078 review #1 a new point dragged onto a neighbour's beat keeps the neighbour (a jump)", () => {
    const points = [p(0, -10), p(4, -3), p(8, 0), p(8, -6)];
    // Press at beat 6 (between 4 and the jump at 8), then drag to 8.
    const index = insertionIndex(points, 6);
    expect(dragLimits(points, index, true)).toEqual({ min: 4, max: 8 });
    const right = insertPoint(points, index, 8, -1);
    expect(right.points).toEqual([p(0, -10), p(4, -3), p(8, -1), p(8, 0), p(8, -6)]);
    expect(right.request).toEqual({
      points: [
        { beat: 8, value: -1, curve: 0 },
        { beat: 8, value: 0, curve: 0 },
        { beat: 8, value: -6, curve: 0 },
      ],
      start: 8,
      end: 8,
    });
    // Dragged left onto the previous point: inserted after it, the point is kept.
    const left = insertPoint(points, index, 4, -2);
    expect(left.points).toEqual([p(0, -10), p(4, -3), p(4, -2), p(8, 0), p(8, -6)]);
    expect(left.request).toEqual({
      points: [
        { beat: 4, value: -3, curve: 0 },
        { beat: 4, value: -2, curve: 0 },
      ],
      start: 4,
      end: 4,
    });
    // Between the neighbours only the new point is sent.
    expect(insertPoint(points, index, 5, 0).request).toEqual({
      points: [{ beat: 5, value: 0, curve: 0 }],
      start: 5,
      end: 5,
    });
  });

  it("T-078 review #6 backs off a failing fetch per key and reports only its first failure", () => {
    const backoff = new FetchBackoff();
    const key = "points\n1\nvolume\nh1";
    expect(backoff.remaining(key, 0)).toBe(0);
    expect(backoff.failed(key, 0)).toEqual({ first: true, wait: FETCH_BACKOFF_MS });
    expect(backoff.remaining(key, 10)).toBe(FETCH_BACKOFF_MS - 10);
    expect(backoff.remaining(key, FETCH_BACKOFF_MS)).toBe(0);
    expect(backoff.failed(key, FETCH_BACKOFF_MS)).toEqual({ first: false, wait: 2 * FETCH_BACKOFF_MS });
    for (let i = 0; i < 20; i += 1) backoff.failed(key, 0);
    expect(backoff.remaining(key, 0)).toBe(FETCH_BACKOFF_MAX_MS);
    // Another key (a new pointsHash) is fetched at once; success or a reconnect forgets the failures.
    expect(backoff.remaining("points\n1\nvolume\nh2", 0)).toBe(0);
    backoff.succeeded(key);
    expect(backoff.remaining(key, 0)).toBe(0);
    backoff.failed(key, 0);
    backoff.clear();
    expect(backoff.failed(key, 0).first).toBe(true);
  });

  it("draws the line flat before the first and after the last point", () => {
    expect(automationPath("pan", [], 10, 100)).toBe("");
    expect(automationPath("pan", [p(2, -1), p(4, 1)], 10, 100)).toBe("M0 100L20 100L40 0H100");
  });
});

/** What the engine does with an automation.setPoints request (ADR-086): start..end replaced, stable by beat. */
function applyRequest(
  lane: readonly AutomationPoint[],
  request: AutomationEdit["request"],
): AutomationPoint[] {
  const given = request.points.map((point) => p(point.beat, point.value, point.curve ?? 0));
  const start = request.start ?? Math.min(...given.map((point) => point.beat));
  const end = request.end ?? Math.max(...given.map((point) => point.beat));
  const kept = lane.filter((point) => point.beat < start || point.beat > end);
  return [...kept, ...given].sort((a, b) => a.beat - b.beat);
}

describe("T-102 live breakpoint gesture requests", () => {
  const base = [p(0, -20), p(4, -10), p(8, -6)];

  it("widens the touched range with each edit", () => {
    let range: BeatRange = { start: 4, end: 4 };
    range = widenRange(range, movePoint(base, 1, 6, -3));
    expect(range).toEqual({ start: 4, end: 6 });
    range = widenRange(range, movePoint(base, 1, 2, -3));
    expect(range).toEqual({ start: 2, end: 6 });
    expect(widenRange(range, { points: [], request: { points: [] } })).toEqual(range);
  });

  it("each call leaves exactly the dragged lane, whatever earlier calls left in the engine", () => {
    // A point dragged right, then back left past its start; some calls are dropped (rate limit).
    const beats = [5, 6, 7, 5, 3, 2.5, 3.5];
    let range: BeatRange = { start: 4, end: 4 };
    let engine: AutomationPoint[] = [...base];
    beats.forEach((beat, i) => {
      const edit = movePoint(base, 1, beat, -3 - i);
      range = widenRange(range, edit);
      if (i % 2 === 0) {
        engine = applyRequest(engine, gestureRequest(edit.points, range));
        expect(engine).toEqual(edit.points);
      }
    });
    // The end call (or a cancel back to the base) is exact too.
    const last = movePoint(base, 1, 3.5, -9);
    expect(applyRequest(engine, gestureRequest(last.points, widenRange(range, last)))).toEqual(last.points);
    expect(applyRequest(engine, gestureRequest(base, range))).toEqual(base);
  });

  it("a new point dragged onto a neighbour keeps the neighbour (jump order preserved)", () => {
    let range: BeatRange = { start: 6, end: 6 };
    const press = addPoint(base, 6, -12);
    range = widenRange(range, press);
    let engine = applyRequest(base, gestureRequest(press.points, range));
    const onNeighbour = insertPoint(base, 2, 8, -12);
    range = widenRange(range, onNeighbour);
    engine = applyRequest(engine, gestureRequest(onNeighbour.points, range));
    expect(engine).toEqual([p(0, -20), p(4, -10), p(8, -12), p(8, -6)]);
    expect(gestureRequest(onNeighbour.points, range)).toEqual({
      points: [
        { beat: 8, value: -12, curve: 0 },
        { beat: 8, value: -6, curve: 0 },
      ],
      start: 6,
      end: 8,
    });
  });
});
