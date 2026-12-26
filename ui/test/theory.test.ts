// T-129: the theory module of the UI is the engine's (tests/unit/TheoryTests.cpp writes the table).
import { readFileSync } from "node:fs";
import type { KeyChange } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import {
  ALL_ROOTS,
  ALL_SCALES,
  CHORD_TYPES,
  chordPitchClasses,
  chordSymbol,
  diatonicSevenths,
  diatonicTriads,
  keyAt,
  keyName,
  keyNoteNames,
  keyPitchClasses,
  rootPitchClass,
  spellNote,
  usualSpelling,
  type Chord,
  type Key,
} from "../src/theory/theory";

interface TableKey extends Key {
  name: string;
  usualRoot: string;
  pitchClasses: number[];
  notes: string[];
  /** The names of the pitch classes 0 to 11 in this key. */
  spelling: string[];
  /** By scale degree: symbol and pitch classes. */
  triads: [string, number[]][];
  sevenths: [string, number[]][];
}

const table = JSON.parse(
  readFileSync(new URL("../../tests/fixtures/theory-table.json", import.meta.url), "utf8"),
) as {
  chordTypes: Record<string, { suffix: string; intervals: number[] }>;
  keys: TableKey[];
};

const chordsOf = (key: Key, chords: Chord[]): [string, number[]][] =>
  chords.map((chord) => [chordSymbol(key, chord), chordPitchClasses(chord)]);

describe("T-129 theory module", () => {
  it("T-129 AC2 the UI has every root, scale and chord type of the engine", () => {
    expect(table.keys.map(keyName).sort()).toEqual(
      ALL_ROOTS.flatMap((root) => ALL_SCALES.map((scale) => keyName({ root, scale }))).sort(),
    );
    expect(CHORD_TYPES).toEqual(table.chordTypes);
  });

  it.each(table.keys)("T-129 AC2 the UI has the engine's notes and chords: $name", (entry) => {
    const key: Key = { root: entry.root, scale: entry.scale };
    expect(keyName(key)).toBe(entry.name);
    expect(usualSpelling(key)).toEqual({ root: entry.usualRoot, scale: entry.scale });
    expect(rootPitchClass(key.root)).toBe(entry.pitchClasses[0]);
    expect(keyPitchClasses(key)).toEqual(entry.pitchClasses);
    expect(keyNoteNames(key)).toEqual(entry.notes);
    expect(Array.from({ length: 12 }, (_, pitchClass) => spellNote(key, pitchClass))).toEqual(entry.spelling);
    expect(chordsOf(key, diatonicTriads(key))).toEqual(entry.triads);
    expect(chordsOf(key, diatonicSevenths(key))).toEqual(entry.sevenths);
  });

  it("T-129 a key change holds until the next one, and nothing before the first means no key", () => {
    const change = (start: number, name: string): KeyChange => ({
      id: name,
      start,
      root: "A",
      scale: "minor",
      name,
      notes: [],
    });
    const changes = [change(8, "first"), change(16, "second")];
    expect([0, 8, 15.9, 16, 100].map((beat) => keyAt(changes, beat)?.name)).toEqual([
      undefined,
      "first",
      "first",
      "second",
      "second",
    ]);
    expect(keyAt([], 0)).toBeUndefined();
  });
});
