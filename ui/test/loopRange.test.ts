// T-220: what a looped clip plays where, and the range that the piano roll uses for it.
import { describe, expect, it } from "vitest";
import type { Clip, Note } from "@vibe-daw/schema";
import { contentBeatAt, loopRepeats } from "../src/arrangement/clipLoop";
import { pasteBeatAtPlayhead, placeCopies } from "../src/pianoroll/noteClipboard";
import {
  MIN_FREE_LENGTH,
  clampMove,
  dragUpdates,
  drawnSpan,
  placeNewNote,
  resizeStartUpdates,
} from "../src/pianoroll/noteEditing";
import { contentOrigin, isInRange, notesRange } from "../src/pianoroll/noteRange";
import { clipBeatRange } from "../src/pianoroll/pianoRollMath";

const FOUR_FOUR = { numerator: 4, denominator: 4 };
const note = (id: string, start: number, length: number): Note => ({
  id,
  pitch: 60,
  start,
  length,
  velocity: 100,
  muted: false,
});
const clip = (start: number, length: number, loop?: [start: number, length: number, offset: number]): Clip =>
  ({
    id: "c",
    start,
    length,
    ...(loop === undefined ? {} : { loop: { start: loop[0], length: loop[1], offset: loop[2] } }),
  }) as Clip;

describe("T-220 AC3 the content beat at a song beat", () => {
  it("runs through the loop in every repeat, from the offset to the part repeat at the end", () => {
    // Content 4 to 8, the clip starts one beat into it and ends in the middle of the third repeat.
    const looped = clip(8, 9, [4, 4, 1]);
    const beats = [8, 10.5, 11, 14.5, 15, 16.5].map((beat) => contentBeatAt(looped, beat));
    expect(beats).toEqual([5, 7.5, 4, 7.5, 4, 5.5]);
    for (const outside of [0, 7.99, 17, 30]) expect(contentBeatAt(looped, outside)).toBeNull();
  });

  it("starts exactly at the loop start when the beats carry rounding errors", () => {
    const looped = clip(0, 10, [0, 0.333333333, 0]);
    for (let repeat = 1; repeat < 30; repeat++) {
      expect(contentBeatAt(looped, repeat * 0.333333333)).toBeCloseTo(0, 6);
    }
  });

  it("is the beat from the clip start without a loop", () => {
    expect(contentBeatAt(clip(8, 4), 9.5)).toBe(1.5);
    expect(contentBeatAt(clip(8, 4), 12)).toBeNull();
  });

  it("counts the repeats, also parts of one", () => {
    expect(loopRepeats(clip(0, 20, [0, 4, 0]))).toBe("5");
    expect(loopRepeats(clip(0, 10, [0, 4, 1]))).toBe("2.5");
    expect(loopRepeats(clip(0, 4, [0, 8, 0]))).toBe("0.5");
    expect(loopRepeats(clip(0, 4))).toBeNull();
  });
});

describe("T-220 AC1 the shown range", () => {
  it("is the loop, where its first repeat lies in the song", () => {
    const shown = (looped: Clip) => clipBeatRange(looped, [note("a", 0, 40)], FOUR_FOUR);
    expect(shown(clip(8, 20, [0, 4, 0]))).toEqual({ start: 8, end: 12 });
    // The clip starts in the middle of the first repeat.
    expect(shown(clip(9, 20, [0, 4, 1]))).toEqual({ start: 8, end: 12 });
    // Longer than the clip, and not from the start of the content.
    expect(shown(clip(8, 4, [4, 8, 0]))).toEqual({ start: 8, end: 16 });
    expect(contentOrigin(clip(8, 4, [4, 8, 0]))).toBe(4);
    // The first repeat would begin before the song: the next one, at beat 3. It lies across a bar line.
    expect(shown(clip(0, 20, [0, 4, 1]))).toEqual({ start: 0, end: 8 });
    expect(contentOrigin(clip(0, 20, [0, 4, 1]))).toBe(3);
  });

  it("reaches to the notes outside the loop on request", () => {
    const looped = clip(8, 20, [4, 4, 0]);
    const notes = [note("a", 0, 1), note("b", 5, 1), note("c", 13, 1)];
    expect(clipBeatRange(looped, notes, FOUR_FOUR, true)).toEqual({ start: 4, end: 20 });
  });

  it("is the whole clip with all notes without a loop", () => {
    expect(clipBeatRange(clip(9, 4), [note("a", 0, 9)], FOUR_FOUR)).toEqual({ start: 8, end: 20 });
  });

  it("contains the notes that sound in the loop, also those that begin before it", () => {
    const range = notesRange(clip(0, 20, [4, 4, 0]));
    const heard = (start: number, length: number): boolean => isInRange({ start, length }, range);
    expect([heard(3, 1), heard(3, 2), heard(4, 1), heard(7.9, 5), heard(8, 1)]).toEqual([
      false,
      true,
      true,
      true,
      false,
    ]);
  });
});

describe("T-220 AC2 edits stay inside a loop that does not begin at 0", () => {
  const looped = clip(9, 20, [4, 4, 1]);
  const range = notesRange(looped);

  it("moves", () => {
    const move = (start: number, beats: number, step: number | null): number =>
      clampMove([note("a", start, 1)], { beats, semitones: 0 }, range, step).beats;
    expect(move(5, -3, 0.25)).toBe(-1);
    expect(move(5, -3, null)).toBe(-1);
    expect(move(5, 9, 0.25)).toBe(2.75);
    // A note before the loop comes inside to the right, and does not turn round.
    expect(move(1, 0.25, 0.25)).toBe(3);
    expect(move(1, -0.25, 0.25)).toBe(0);
    expect(move(1, -0.25, null)).toBe(0);
  });

  it("the left edge", () => {
    const resize = (start: number, length: number, beats: number) =>
      resizeStartUpdates([note("a", start, length)], beats, range, 0.25);
    expect(resize(5, 1, -3)).toEqual([{ id: "a", start: 4, length: 2 }]);
    expect(resize(3, 3, -0.5)).toEqual([]);
    expect(resize(3, 3, 0.5)).toEqual([]);
    expect(resize(3, 3, 1.5)).toEqual([{ id: "a", start: 4.5, length: 1.5 }]);
  });

  it("the right edge stops at the loop end, but does not shorten a longer note", () => {
    const resize = (length: number, deltaBeats: number) =>
      dragUpdates(
        { kind: "resize", ids: new Set(["a"]), deltaBeats, step: 0.25 },
        [note("a", 7, length)],
        looped,
      );
    expect(resize(0.5, 3)).toEqual([{ id: "a", length: 1 }]);
    expect(resize(2, 3)).toEqual([]);
    expect(resize(2, -0.5)).toEqual([{ id: "a", length: 1.5 }]);
  });

  it("drawn notes", () => {
    expect(drawnSpan({ start: 5, end: 5.25 }, 1, looped, 0.25)).toEqual({ start: 4, length: 1.25 });
    expect(placeNewNote(7, 4, looped)).toEqual({ start: 7, length: 1 });
    expect(placeNewNote(7.99, 4, looped)).toEqual({ start: 7.99, length: MIN_FREE_LENGTH });
    expect(placeNewNote(7, 4, clip(9, 8))).toEqual({ start: 7, length: 4 });
  });

  it("copies, and the paste place without a playhead in the clip", () => {
    expect(pasteBeatAtPlayhead(looped, null, 0.25)).toBe(4);
    expect(pasteBeatAtPlayhead(looped, 40, 0.25)).toBe(4);
    expect(pasteBeatAtPlayhead(looped, 12.1, 0.25)).toBe(4);
    const { placed, leftOut } = placeCopies([note("a", 0, 1), note("b", 4, 1), note("c", 7, 1)], 1, looped);
    expect(placed.map(({ start }) => start)).toEqual([5]);
    expect(leftOut).toBe(2);
  });
});
