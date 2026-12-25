// T-219: which repeats of a looped clip are drawn, where they begin, and what one pass contains.
import { describe, expect, it } from "vitest";
import {
  drawnPixels,
  markedRepeats,
  notesInLoop,
  repeatsInRange,
  repeatStart,
} from "../src/arrangement/clipRepeats";
import { firstPoints, levelOnly } from "../src/arrangement/waveform";

const everything = { from: 0, to: Number.POSITIVE_INFINITY };

describe("T-219 AC1 repeats of a looped clip", () => {
  it("one bar over five bars: five repeats, four marks", () => {
    const loop = { start: 0, length: 4, offset: 0 };
    const repeats = repeatsInRange(loop, 20, everything);
    expect(repeats.map((index) => repeatStart(loop, index))).toEqual([0, 4, 8, 12, 16]);
    expect(markedRepeats(loop, 20, everything).map((index) => repeatStart(loop, index))).toEqual([
      4, 8, 12, 16,
    ]);
  });

  it("an offset begins inside a repeat, and the last repeat may be a part", () => {
    const loop = { start: 1, length: 4, offset: 3 };
    expect(repeatsInRange(loop, 10, everything).map((index) => repeatStart(loop, index))).toEqual([
      -3, 1, 5, 9,
    ]);
    expect(markedRepeats(loop, 10, everything).map((index) => repeatStart(loop, index))).toEqual([1, 5, 9]);
  });

  it("rounded beats make no extra repeat or mark at the clip edges", () => {
    const loop = { start: 0, length: 1.333333, offset: 0 };
    expect(repeatsInRange(loop, 4, everything)).toEqual([0, 1, 2]);
    expect(markedRepeats(loop, 4, everything)).toEqual([1, 2]);
    expect(repeatsInRange({ start: 0, length: 4, offset: 0 }, 3, everything)).toEqual([0]);
  });

  it("notes are cut at both ends of the loop, notes outside are left out", () => {
    const note = (start: number, length: number) => ({ start, length });
    expect(
      notesInLoop([note(0, 1), note(1.5, 1), note(3, 1), note(5, 4), note(6, 1)], {
        start: 2,
        length: 4,
        offset: 1,
      }),
    ).toEqual([note(0, 0.5), note(1, 1), note(3, 1)]);
  });
});

describe("T-219 AC4 only what is in view", () => {
  it("5000 repeats: those in the range, whatever the position", () => {
    const loop = { start: 0, length: 1, offset: 0.5 };
    expect(repeatsInRange(loop, 5000, { from: 3000, to: 3004 })).toEqual([3000, 3001, 3002, 3003, 3004]);
    expect(repeatsInRange(loop, 5000, { from: 6000, to: 6100 })).toEqual([]);
    expect(repeatsInRange(loop, 5000, { from: -100, to: -1 })).toEqual([]);
  });

  it("the drawn range covers the view with room on both sides and changes in steps", () => {
    for (const scrollLeft of [0, 100, 511, 512, 5000.5]) {
      const { fromPx, toPx } = drawnPixels(scrollLeft, 1000);
      expect(fromPx).toBeLessThanOrEqual(Math.max(0, scrollLeft - 512));
      expect(toPx).toBeGreaterThanOrEqual(scrollLeft + 1000 + 512);
      expect(toPx - fromPx).toBeLessThanOrEqual(1000 + 4 * 512);
    }
    expect(drawnPixels(600, 1000)).toEqual(drawnPixels(700, 1000));
  });
});

describe("T-219 AC2 peaks of one pass", () => {
  const peaks = { points: 3, channels: [{ min: [-0.1, -0.5, 0], max: [0.2, 0.1, 0.7] }] };
  it("cuts peaks that are longer than the loop", () => {
    expect(firstPoints(peaks, 2)).toEqual({ points: 2, channels: [{ min: [-0.1, -0.5], max: [0.2, 0.1] }] });
    expect(firstPoints(peaks, 3)).toBe(peaks);
  });
  it("gives the level of all points for repeats too narrow for a waveform", () => {
    expect(levelOnly(peaks)).toEqual({ points: 2, channels: [{ min: [-0.5, -0.5], max: [0.7, 0.7] }] });
  });
});
