// When and how loud the built-in delay repeats a sound (engine: audio::BuiltinDelayPlugin), T-165. Proved against the
// engine in tests/unit/PanelCurveTests.cpp with test/timeEffects.test.ts.

export interface DelaySettings {
  /** ms, used without sync. */
  time: number;
  synced: boolean;
  /** Index in the choices of the parameter `noteValue`. */
  noteValue: number;
  /** 0..95 %. */
  feedback: number;
  /** 0..100 %. */
  mix: number;
}

export const NOTE_VALUES = 18;

/** Length in quarter notes, as the engine's delayNoteBeats(): 1/1, 1/1 dotted, 1/1 triplet, 1/2, ... 1/32 triplet. */
export function noteBeats(index: number): number {
  const straight = 4 / 2 ** Math.floor(index / 3);
  return straight * ([1, 1.5, 2 / 3][index % 3] ?? 1);
}

/** The note values from the shortest to the longest. */
export const notesByLength: readonly number[] = Array.from({ length: NOTE_VALUES }, (_, index) => index).sort(
  (a, b) => noteBeats(a) - noteBeats(b),
);

export const noteMs = (index: number, bpm: number): number => (noteBeats(index) * 60000) / bpm;

/** The time between two repeats in ms. */
export const delayMs = ({ synced, noteValue, time }: DelaySettings, bpm: number): number =>
  synced ? noteMs(noteValue, bpm) : time;

/** Level in dB of the dry sound (0) or of a repeat (1, 2, ...), against the sound that comes in. */
export function repeatDb({ mix, feedback }: DelaySettings, repeat: number): number {
  const wet = mix / 100;
  return 20 * Math.log10(repeat === 0 ? 1 - wet : wet * (feedback / 100) ** (repeat - 1));
}

/** The note value whose length is nearest to `ms`. */
export function nearestNote(ms: number, bpm: number): number {
  const distance = (index: number): number => Math.abs(noteMs(index, bpm) - ms);
  return notesByLength.reduce((best, index) => (distance(index) < distance(best) ? index : best));
}

/** The note value `steps` places longer (above 0) or shorter. */
export function noteStep(from: number, steps: number): number {
  const place = Math.min(NOTE_VALUES - 1, Math.max(0, notesByLength.indexOf(Math.round(from)) + steps));
  return notesByLength[place] ?? from;
}
