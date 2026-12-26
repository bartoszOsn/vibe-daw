// T-129: scales and chords: pitch classes, note spelling and diatonic chords. Pure functions of a key.
//
// The same module as the engine's (engine/include/vibe/theory/Theory.h, where the rules are explained). Both are checked
// against tests/fixtures/theory-table.json, which the engine's test writes: change both sides together.
//
// A pitch class is 0..11 with C = 0, i.e. MIDI note number modulo 12. Spelling uses the line of fifths
// (... Bb F C G D A E B F# C# ..., C = 0): one position gives both the pitch class and the name.
import type { KeyChange, KeyRoot, Scale } from "@vibe-daw/schema";

export interface Key {
  root: KeyRoot;
  scale: Scale;
}

interface ScaleInfo {
  name: string;
  /** The notes from the root up, as positions on the line of fifths relative to the root. */
  fifths: readonly number[];
  /** The key signature relative to that of the major scale on the same root. */
  signature: number;
  /** The scale with seven notes that chords are built from. */
  chordScale?: Scale;
}

// A Record: a scale added to the schema is a type error here until it has an entry.
const SCALES: Readonly<Record<Scale, ScaleInfo>> = {
  major: { name: "major", fifths: [0, 2, 4, -1, 1, 3, 5], signature: 0, chordScale: "major" },
  minor: { name: "minor", fifths: [0, 2, -3, -1, 1, -4, -2], signature: -3, chordScale: "minor" },
  harmonicMinor: {
    name: "harmonic minor",
    fifths: [0, 2, -3, -1, 1, -4, 5],
    signature: -3,
    chordScale: "harmonicMinor",
  },
  melodicMinor: {
    name: "melodic minor",
    fifths: [0, 2, -3, -1, 1, 3, 5],
    signature: -3,
    chordScale: "melodicMinor",
  },
  dorian: { name: "dorian", fifths: [0, 2, -3, -1, 1, 3, -2], signature: -2, chordScale: "dorian" },
  phrygian: { name: "phrygian", fifths: [0, -5, -3, -1, 1, -4, -2], signature: -4, chordScale: "phrygian" },
  lydian: { name: "lydian", fifths: [0, 2, 4, 6, 1, 3, 5], signature: 1, chordScale: "lydian" },
  mixolydian: {
    name: "mixolydian",
    fifths: [0, 2, 4, -1, 1, 3, -2],
    signature: -1,
    chordScale: "mixolydian",
  },
  locrian: { name: "locrian", fifths: [0, -5, -3, -1, -6, -4, -2], signature: -5, chordScale: "locrian" },
  majorPentatonic: { name: "major pentatonic", fifths: [0, 2, 4, 1, 3], signature: 0, chordScale: "major" },
  minorPentatonic: {
    name: "minor pentatonic",
    fifths: [0, -3, -1, 1, -2],
    signature: -3,
    chordScale: "minor",
  },
  blues: { name: "blues", fifths: [0, -3, -1, -6, 1, -2], signature: -3, chordScale: "minor" },
  chromatic: { name: "chromatic", fifths: [0, -5, 2, -3, 4, -1, 6, 1, -4, 3, -2, 5], signature: 0 },
};

const ROOTS: Readonly<Record<KeyRoot, number>> = {
  C: 0,
  "C#": 7,
  Db: -5,
  D: 2,
  "D#": 9,
  Eb: -3,
  E: 4,
  F: -1,
  "F#": 6,
  Gb: -6,
  G: 1,
  "G#": 8,
  Ab: -4,
  A: 3,
  "A#": 10,
  Bb: -2,
  B: 5,
};

export const ALL_SCALES = Object.keys(SCALES) as readonly Scale[];
export const ALL_ROOTS = Object.keys(ROOTS) as readonly KeyRoot[];

/** Keys have at most this many sharps or flats. */
const MAX_ACCIDENTALS = 7;

const positiveModulo = (value: number, divisor: number): number => ((value % divisor) + divisor) % divisor;
const pitchClassAt = (fifths: number): number => positiveModulo(fifths * 7, 12);

function noteNameAt(fifths: number): string {
  const letter = positiveModulo(fifths + 1, 7);
  const sharps = (fifths + 1 - letter) / 7; // negative: flats
  return "FCGDAEB".charAt(letter) + (sharps < 0 ? "b" : "#").repeat(Math.abs(sharps));
}

export function rootPitchClass(root: KeyRoot): number {
  return pitchClassAt(ROOTS[root]);
}

/** The name of a scale alone, for lists: "harmonic minor". */
export function scaleName(scale: Scale): string {
  return SCALES[scale].name;
}

/** "F# minor", "Eb harmonic minor": the `name` of a KeyChange. */
export function keyName({ root, scale }: Key): string {
  return `${root} ${SCALES[scale].name}`;
}

/** The key as the engine stores it: the other name of the root if the key had more than seven sharps or flats. */
export function usualSpelling(key: Key): Key {
  const signature = ROOTS[key.root] + SCALES[key.scale].signature;
  if (Math.abs(signature) <= MAX_ACCIDENTALS) return key;
  const wanted = ROOTS[key.root] + (signature > 0 ? -12 : 12);
  const root = ALL_ROOTS.find((name) => ROOTS[name] === wanted);
  return root === undefined ? key : { ...key, root };
}

/** The pitch classes of the scale, from the root up. */
export function keyPitchClasses({ root, scale }: Key): number[] {
  return SCALES[scale].fifths.map((fifths) => pitchClassAt(ROOTS[root] + fifths));
}

/** The notes of the scale, from the root up, as spelled in this key: D minor has Bb, not A#. */
export function keyNoteNames({ root, scale }: Key): string[] {
  return SCALES[scale].fifths.map((fifths) => noteNameAt(ROOTS[root] + fifths));
}

/** The name of any note (pitch class or MIDI note number) in this key, without octave: C# in D minor, Bb in C major. */
export function spellNote({ root, scale }: Key, note: number): string {
  const wanted = positiveModulo(note, 12);
  const position = [...SCALES[scale].fifths, ...SCALES.chromatic.fifths]
    .map((fifths) => ROOTS[root] + fifths)
    .find((fifths) => pitchClassAt(fifths) === wanted);
  if (position === undefined) throw new RangeError(`not a note: ${note}`);
  return noteNameAt(position);
}

export interface ChordTypeInfo {
  /** What follows the root in a chord symbol: "m7" in "Am7". */
  suffix: string;
  /** Semitones above the root. */
  intervals: readonly number[];
}

export const CHORD_TYPES = {
  major: { suffix: "", intervals: [0, 4, 7] },
  minor: { suffix: "m", intervals: [0, 3, 7] },
  diminished: { suffix: "dim", intervals: [0, 3, 6] },
  augmented: { suffix: "aug", intervals: [0, 4, 8] },
  major7: { suffix: "maj7", intervals: [0, 4, 7, 11] },
  dominant7: { suffix: "7", intervals: [0, 4, 7, 10] },
  minor7: { suffix: "m7", intervals: [0, 3, 7, 10] },
  halfDiminished7: { suffix: "m7b5", intervals: [0, 3, 6, 10] },
  diminished7: { suffix: "dim7", intervals: [0, 3, 6, 9] },
  minorMajor7: { suffix: "m(maj7)", intervals: [0, 3, 7, 11] },
  augmentedMajor7: { suffix: "maj7#5", intervals: [0, 4, 8, 11] },
} as const satisfies Record<string, ChordTypeInfo>;

export type ChordType = keyof typeof CHORD_TYPES;

export interface Chord {
  /** Pitch class. */
  root: number;
  type: ChordType;
}

/** The chord's pitch classes from its root up. */
export function chordPitchClasses({ root, type }: Chord): number[] {
  return CHORD_TYPES[type].intervals.map((interval) => positiveModulo(root + interval, 12));
}

/** The chord symbol, its root spelled in `key`: "Bbmaj7". */
export function chordSymbol(key: Key, { root, type }: Chord): string {
  return spellNote(key, root) + CHORD_TYPES[type].suffix;
}

function stackThirds(key: Key, noteCount: number): Chord[] {
  const { chordScale } = SCALES[key.scale];
  if (!chordScale) return [];
  const own = keyPitchClasses(key);
  const degrees = keyPitchClasses({ root: key.root, scale: chordScale });
  return degrees.flatMap((root, degree) => {
    const notes = Array.from(
      { length: noteCount },
      (_, i) => degrees[(degree + 2 * i) % degrees.length] ?? root,
    );
    if (!notes.every((note) => own.includes(note))) return [];
    const intervals = notes.map((note) => positiveModulo(note - root, 12)).join();
    const type = (Object.keys(CHORD_TYPES) as ChordType[]).find(
      (name) => CHORD_TYPES[name].intervals.join() === intervals,
    );
    if (!type) throw new Error(`a diatonic chord of ${keyName(key)} has no chord type`);
    return [{ root, type }];
  });
}

/**
 * The diatonic triads, by scale degree. The pentatonic scales and blues have the chords of their major or minor scale
 * that use only their own notes (A minor pentatonic: Am and C). The chromatic scale has none: every chord would fit.
 */
export function diatonicTriads(key: Key): Chord[] {
  return stackThirds(key, 3);
}

/** The diatonic seventh chords, by scale degree, with the same rule as diatonicTriads(). */
export function diatonicSevenths(key: Key): Chord[] {
  return stackThirds(key, 4);
}

/** The key that holds at `beat`: that of the last change (project.keyChanges, by start) not after it; undefined before
 * the first one and in a project without a key, which does not mean C major. */
export function keyAt(keyChanges: readonly KeyChange[], beat: number): KeyChange | undefined {
  return keyChanges.filter((change) => change.start <= beat).at(-1);
}
