import { describe, expect, it } from "vitest";
import type { Note } from "@vibe-daw/schema";
import {
  MIN_FREE_LENGTH,
  clampMove,
  drawnSpan,
  resizeStartUpdates,
  snapDrag,
} from "../src/pianoroll/noteEditing";

const note = (id: string, start: number, length: number): Note => ({
  id,
  pitch: 60,
  start,
  length,
  velocity: 100,
  muted: false,
});

/** The notes of a clip of 8 beats. */
const CLIP = { start: 0, end: 8 };

describe("T-172 AC3 left edge resize", () => {
  it("keeps the end and stops one grid step before it", () => {
    expect(resizeStartUpdates([note("a", 1, 2)], 0.5, CLIP, 0.25)).toEqual([
      { id: "a", start: 1.5, length: 1.5 },
    ]);
    expect(resizeStartUpdates([note("a", 1, 2)], 5, CLIP, 0.25)).toEqual([
      { id: "a", start: 2.75, length: 0.25 },
    ]);
    expect(resizeStartUpdates([note("a", 1, 2)], 5, CLIP, null)).toEqual([
      { id: "a", start: 3 - MIN_FREE_LENGTH, length: MIN_FREE_LENGTH },
    ]);
  });

  it("stops at the clip start", () => {
    expect(resizeStartUpdates([note("a", 0.3, 1)], -2, CLIP, 0.25)).toEqual([
      { id: "a", start: 0, length: 1.3 },
    ]);
  });

  it("limits every note by itself and leaves unchanged notes out", () => {
    const notes = [note("a", 0, 1), note("b", 1, 0.5), note("c", 2, 4)];
    expect(resizeStartUpdates(notes, 1, CLIP, 0.25)).toEqual([
      { id: "a", start: 0.75, length: 0.25 },
      { id: "b", start: 1.25, length: 0.25 },
      { id: "c", start: 3, length: 3 },
    ]);
    expect(resizeStartUpdates(notes, -0.5, CLIP, 0.25).map(({ id }) => id)).toEqual(["b", "c"]);
  });

  it("does not lengthen a note that is shorter than a grid step", () => {
    expect(resizeStartUpdates([note("a", 1, 0.1)], 0.25, CLIP, 0.25)).toEqual([]);
  });

  it("keeps the start of a note that crosses the clip end inside the clip", () => {
    expect(resizeStartUpdates([note("a", 6, 4)], 3, CLIP, 0.25)).toEqual([
      { id: "a", start: 7.75, length: 2.25 },
    ]);
    expect(resizeStartUpdates([note("a", 6, 4)], 3, CLIP, null)).toEqual([
      { id: "a", start: 8 - MIN_FREE_LENGTH, length: 2 + MIN_FREE_LENGTH },
    ]);
  });

  it("changes a note after the clip end only if it gets inside", () => {
    expect(resizeStartUpdates([note("a", 9, 1)], 0.5, CLIP, 0.25)).toEqual([]);
    expect(resizeStartUpdates([note("a", 9, 1)], -0.5, CLIP, 0.25)).toEqual([]);
    expect(resizeStartUpdates([note("a", 9, 1)], -2, CLIP, 0.25)).toEqual([{ id: "a", start: 7, length: 3 }]);
  });
});

describe("T-172 AC2 drawn length", () => {
  const cell = { start: 2, end: 2.25 };
  it("goes from the pressed cell to the nearest grid line, at least one step", () => {
    expect(drawnSpan(cell, 3.4, { start: 0, length: 8 }, 0.25)).toEqual({ start: 2, length: 1.5 });
    expect(drawnSpan(cell, 2.1, { start: 0, length: 8 }, 0.25)).toEqual({ start: 2, length: 0.25 });
    expect(drawnSpan(cell, 0.9, { start: 0, length: 8 }, 0.25)).toEqual({ start: 1, length: 1.25 });
    expect(drawnSpan(cell, 1.95, { start: 0, length: 8 }, 0.25)).toEqual({ start: 2, length: 0.25 });
  });

  it("starts at the clip start at the earliest", () => {
    expect(drawnSpan(cell, -3, { start: 4, length: 8 }, 0.25)).toEqual({ start: 0, length: 2.25 });
  });

  it("uses the grid of the song in a clip that starts off the grid", () => {
    expect(drawnSpan({ start: 0, end: 0.25 }, 1.1, { start: 4.1, length: 8 }, 0.25)).toEqual({
      start: 0,
      length: 1.15,
    });
  });

  it("follows the pointer exactly without a grid, down to the shortest free length", () => {
    expect(drawnSpan({ start: 2, end: 2 }, 2.613, { start: 0, length: 8 }, null)).toEqual({
      start: 2,
      length: 0.613,
    });
    expect(drawnSpan({ start: 2, end: 2 }, 1.5, { start: 0, length: 8 }, null)).toEqual({
      start: 1.5,
      length: 0.5,
    });
    for (const beat of [1.999, 2, 2.001])
      expect(drawnSpan({ start: 2, end: 2 }, beat, { start: 0, length: 8 }, null)).toEqual({
        start: 2,
        length: MIN_FREE_LENGTH,
      });
  });
});

describe("T-172 AC3 moves with Alt", () => {
  it("follow the pointer and stop exactly at the clip start and just before its end", () => {
    expect(snapDrag(1, 0.37, null)).toBe(0.37);
    expect(snapDrag(1.1, 0.37, 0.25)).toBe(0.4);
    const notes = [note("a", 1, 1), note("b", 2, 1)];
    expect(clampMove(notes, { beats: 0.37, semitones: 0 }, CLIP, null).beats).toBe(0.37);
    expect(clampMove(notes, { beats: -5, semitones: 0 }, CLIP, null).beats).toBe(-1);
    expect(clampMove(notes, { beats: 50, semitones: 0 }, CLIP, null).beats).toBe(6 - MIN_FREE_LENGTH);
    // After the end: back inside when dragged to the left, but never against the drag (T-173, finding 8).
    const after = [note("a", 9, 1)];
    expect(clampMove(after, { beats: -0.1, semitones: 0 }, CLIP, null).beats).toBe(-1 - MIN_FREE_LENGTH);
    expect(clampMove(after, { beats: 0.1, semitones: 0 }, CLIP, null).beats).toBe(0);
  });
});
