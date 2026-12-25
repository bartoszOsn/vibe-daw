// T-173: the piano roll's grid list, exact beats on triplet grids, and where copied notes go.
import { describe, expect, it } from "vitest";
import type { Clip, Note } from "@vibe-daw/schema";
import { copyNotes, pasteBeatAtPlayhead, placeCopies, repeatDistance } from "../src/pianoroll/noteClipboard";
import {
  clampMove,
  dragCopies,
  dragUpdates,
  moveUpdates,
  notesEnd,
  placeNote,
  snapFloor,
} from "../src/pianoroll/noteEditing";
import { gridOptions, noteGrid } from "../src/pianoroll/noteGrid";
import { defaultPianoRollSettings, parsePianoRollSettings } from "../src/pianoroll/pianoRollSettings";

const FOUR_FOUR = { numerator: 4, denominator: 4 };
const TRIPLET = 1 / 3;

const note = (id: string, start: number, length: number, more: Partial<Note> = {}): Note => ({
  id,
  pitch: 60,
  start,
  length,
  velocity: 100,
  muted: false,
  ...more,
});
const clip = (start: number, length: number, more: Partial<Clip> = {}): Clip =>
  ({ id: "c", start, length, ...more }) as Clip;

describe("T-173 AC1 grid list", () => {
  it("offers 1/1 to 1/32 with triplets, and adaptive", () => {
    expect(gridOptions.map(({ choice, step }) => [choice, step])).toEqual([
      ["adaptive", null],
      ["1/1", 4],
      ["1/1T", 8 / 3],
      ["1/2", 2],
      ["1/2T", 4 / 3],
      ["1/4", 1],
      ["1/4T", 2 / 3],
      ["1/8", 0.5],
      ["1/8T", 1 / 3],
      ["1/16", 0.25],
      ["1/16T", 1 / 6],
      ["1/32", 0.125],
      ["1/32T", 1 / 12],
    ]);
  });

  it("is remembered; anything unknown is adaptive", () => {
    expect(parsePianoRollSettings('{"grid":"1/8T"}')).toEqual({ ...defaultPianoRollSettings, grid: "1/8T" });
    expect(parsePianoRollSettings('{"notePreview":false}')).toEqual({ notePreview: false, grid: "adaptive" });
    for (const grid of ["1/3", 5, null]) {
      expect(parsePianoRollSettings(JSON.stringify({ grid })).grid).toBe("adaptive");
    }
  });

  it("keeps the chosen step at every zoom; every drawn line lies on it", () => {
    for (const { choice, step } of gridOptions) {
      if (step === null) continue;
      for (const signature of [
        FOUR_FOUR,
        { numerator: 7, denominator: 8 },
        { numerator: 3, denominator: 4 },
      ]) {
        for (const zoom of [1, 7.3, 40, 256]) {
          const grid = noteGrid(signature, zoom, choice);
          expect(grid.snapStep).toBe(step);
          expect(grid.finePx).toBeGreaterThanOrEqual(8);
          const steps = grid.finePx / zoom / step;
          expect(steps).toBeCloseTo(Math.round(steps), 9);
          if (grid.minorPx !== grid.majorPx) {
            const beatSteps = grid.minorPx / zoom / step;
            expect(beatSteps).toBeCloseTo(Math.round(beatSteps), 9);
          }
        }
      }
    }
  });

  it("adaptive follows the zoom as before", () => {
    expect(noteGrid(FOUR_FOUR, 100, "adaptive").snapStep).toBe(0.25);
    expect(noteGrid(FOUR_FOUR, 20, "adaptive").snapStep).toBe(1);
    expect(noteGrid(FOUR_FOUR, 4, "adaptive").snapStep).toBe(4);
  });
});

describe("T-173 AC1 exact beats", () => {
  it.each([
    ["at the song start", 0, 8],
    ["at a triplet", 1.333333333, 8],
    // No grid line to put the notes back on; far below one audio sample all the same.
    ["off every grid", 0.1, 6],
  ])("moving by 1/3 beat 600 times and back does not drift, clip %s", (_, start, digits) => {
    const span = { start, length: 1000 };
    let moved = [note("a", 0, 0.333333333), note("b", 0.333333333, 0.333333334), note("c", 0.05, 0.7)];
    const before = moved;
    const step = (beats: number): void => {
      const updates = moveUpdates(moved, clampMove(moved, { beats, semitones: 0 }, 1000, TRIPLET), span);
      moved = moved.map((one, index) => ({ ...one, ...updates[index] }));
    };
    for (let count = 0; count < 600; count++) step(TRIPLET);
    expect(moved.map((one) => Math.abs(one.start - 200))).toEqual([
      expect.closeTo(0, digits),
      expect.closeTo(TRIPLET, digits),
      expect.closeTo(0.05, 6),
    ]);
    if (start === 0) expect(moved[0]?.start).toBe(200);
    for (let count = 0; count < 600; count++) step(-TRIPLET);
    expect(moved.map((one) => one.start)).toEqual([
      expect.closeTo(before[0]?.start ?? NaN, digits),
      expect.closeTo(before[1]?.start ?? NaN, digits),
      expect.closeTo(0.05, 6),
    ]);
  });

  it("triplets never overlap the next one, also after a resize", () => {
    for (let index = 0; index < 300; index++) {
      const from = snapFloor(index * TRIPLET + 0.01, TRIPLET);
      const next = snapFloor((index + 1) * TRIPLET + 0.01, TRIPLET);
      const span = placeNote(from, TRIPLET, { start: 0, length: 200 });
      expect(span.start).toBe(from);
      expect(Math.round((span.start + span.length) * 1e9)).toBe(Math.round(next * 1e9));
      const [resized] = dragUpdates(
        { kind: "resize", ids: new Set(["a"]), deltaBeats: -0.5, step: TRIPLET },
        [note("a", from, 0.5)],
        { start: 0, length: 200 },
      );
      expect(Math.round((from + (resized?.length ?? 0)) * 1e9)).toBe(Math.round(next * 1e9));
    }
  });
});

describe("T-173 AC2 copies", () => {
  const riff = [
    note("a", 1.5, 0.5, { velocity: 30 }),
    note("b", 1, 0.25, { muted: true }),
    note("c", 3, 1, { pitch: 72 }),
  ];

  it("keep distances, velocity and mute", () => {
    const content = copyNotes(riff);
    expect(content).toEqual({
      span: 3,
      notes: [
        { pitch: 60, start: 0.5, length: 0.5, velocity: 30 },
        { pitch: 60, start: 0, length: 0.25, velocity: 100, muted: true },
        { pitch: 72, start: 2, length: 1, velocity: 100 },
      ],
    });
    expect(copyNotes([])).toBeNull();
  });

  it("leave out what would start at or after the clip end, or the loop end", () => {
    const { notes } = copyNotes(riff) ?? { notes: [] };
    const result = placeCopies(notes, 2, clip(8, 4));
    expect(result.leftOut).toBe(1);
    expect(result.placed.map(({ start }) => start)).toEqual([2.5, 2]);
    const looped = clip(8, 16, { loop: { start: 1, length: 2, offset: 0 } });
    expect(notesEnd(looped)).toBe(3);
    expect(placeCopies(notes, 1, looped).leftOut).toBe(1);
    expect(placeCopies(notes, 4, clip(8, 4)).placed).toEqual([]);
  });

  it("repeat after whole grid steps", () => {
    expect(repeatDistance(3, 0.25)).toBe(3);
    expect(repeatDistance(3.9, 0.25)).toBe(4);
    expect(repeatDistance(0.999999999, TRIPLET)).toBeCloseTo(1, 12);
    expect(repeatDistance(0.01, 1)).toBe(1);
  });

  it("go to the grid line nearest to the playhead, or to the clip start", () => {
    expect(pasteBeatAtPlayhead(clip(8, 8), 10.4, 0.25)).toBe(2.5);
    expect(pasteBeatAtPlayhead(clip(8, 8), 15.95, 0.25)).toBe(7.75);
    expect(pasteBeatAtPlayhead(clip(8, 8), 10.4, TRIPLET)).toBe(2.333333333);
    for (const outside of [null, 0, 16, 20]) expect(pasteBeatAtPlayhead(clip(8, 8), outside, 1)).toBe(0);
    // The third repeat of a loop.
    const looped = clip(8, 16, { loop: { start: 1, length: 4, offset: 1 } });
    expect(pasteBeatAtPlayhead(looped, 17, 0.25)).toBe(3);
  });

  it("of a drag stop where a move stops, and there are none in the old place", () => {
    const ids = new Set(["a", "c"]);
    const copy = (beats: number, semitones: number) =>
      dragCopies({ kind: "copy", ids, delta: { beats, semitones }, step: 0.25 }, riff, clip(0, 4));
    expect(copy(0.5, 1).map(({ pitch, start }) => [pitch, start])).toEqual([
      [61, 2],
      [73, 3.5],
    ]);
    expect(copy(9, 0).map(({ start }) => start)).toEqual([2.25, 3.75]);
    expect(copy(0, 0)).toEqual([]);
  });

  it("and moves stay before the loop end of a looped clip", () => {
    const looped = clip(8, 16, { loop: { start: 1, length: 2, offset: 0 } });
    const inside = [note("a", 0, 1)];
    const ids = new Set(["a", "z"]);
    const delta = { beats: 5, semitones: 0 };
    expect(dragCopies({ kind: "copy", ids, delta, step: 0.25 }, inside, looped)[0]?.start).toBe(2.75);
    expect(dragUpdates({ kind: "move", ids, delta, step: 0.25 }, inside, looped)).toEqual([
      { id: "a", start: 2.75, pitch: 60 },
    ]);
    expect(
      dragUpdates({ kind: "resizeStart", ids, deltaBeats: 4, step: 0.25 }, [note("a", 0, 8)], looped),
    ).toEqual([{ id: "a", start: 2.75, length: 5.25 }]);
    // A note that already lies after the loop end: its pitch can change, but a copy there would be refused.
    const both = [...inside, note("z", 6, 1)];
    const up = { beats: 0, semitones: 1 };
    expect(dragUpdates({ kind: "move", ids, delta: up, step: 0.25 }, both, looped)).toEqual([
      { id: "a", pitch: 61 },
      { id: "z", pitch: 61 },
    ]);
    expect(
      dragCopies({ kind: "copy", ids, delta: up, step: 0.25 }, both, looped).map(({ start }) => start),
    ).toEqual([0]);
  });
});
