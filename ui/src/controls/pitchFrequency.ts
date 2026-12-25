// Notes and their frequencies for the frequency picker (T-162): equal temperament, A4 = 440 Hz, pitches numbered as in
// MIDI (69 = A4). Pitches above 127 are allowed: filters reach 20 kHz, and the highest MIDI note is 12.5 kHz.

/** Range assumed for a control that does not tell its own. */
const AUDIBLE_HZ = { min: 20, max: 20000 } as const;

/** Frequency of a note, rounded to 0.01 Hz: 440 for A4, 130.81 for C3. */
export function frequencyOfPitch(pitch: number): number {
  return Math.round(44000 * 2 ** ((pitch - 69) / 12)) / 100;
}

/** The nearest note, or null if there is none (0 Hz, no number). */
export function nearestPitch(hz: number | null): number | null {
  return hz !== null && hz > 0 && Number.isFinite(hz) ? Math.round(69 + 12 * Math.log2(hz / 440)) : null;
}

export interface PitchRange {
  low: number;
  high: number;
}

/** The notes whose frequency lies between `min` and `max`, or null if there is none. */
export function pitchesBetween(
  min: number = AUDIBLE_HZ.min,
  max: number = AUDIBLE_HZ.max,
): PitchRange | null {
  // From C-1, the lowest note the piano roll names.
  let low = nearestPitch(min) ?? 0;
  if (low < 0) low = 0;
  while (frequencyOfPitch(low) < min) low += 1;
  let high = nearestPitch(max) ?? -1;
  while (frequencyOfPitch(high) > max) high -= 1;
  return low <= high ? { low, high } : null;
}
