// Mixer value scales, formatting and reading of typed values for the mixer controls (T-055, T-161). Ranges and meanings come
// from the command schema (mixer.setVolume, mixer.setPan, MixerMeters, ADR-057/059).
import { normalizeNumberText } from "../controls/numberText";

/** Track volume range in dB; the minimum means -inf (silence). */
export const VOLUME_MIN_DB = -100;
export const VOLUME_MAX_DB = 6;
/** Pan range: -1 hard left, 0 centre, 1 hard right. */
export const PAN_MIN = -1;
export const PAN_MAX = 1;
/** Meter levels at or below this stand for -inf (JSON has no infinity). */
export const METER_SILENCE_DB = -160;
/** Lowest and highest level the meter shows (bottom and top of the bar). */
export const METER_FLOOR_DB = -60;
export const METER_CEILING_DB = 6;

const clamp = (value: number, min: number, max: number): number => Math.min(max, Math.max(min, value));

/**
 * Fader curve: position 0..1 on the volume slider ↔ dB. Gain grows with the cube of the position
 * (dB = 60·log10(p) + 6), so 0 dB sits at about 79 % of the travel and -12 dB at the middle, like a
 * hardware fader; positions below the -100 dB point mean -inf.
 */
const CURVE_DB_PER_DECADE = 60;

export function volumeDbToPosition(volumeDb: number): number {
  if (volumeDb <= VOLUME_MIN_DB) return 0;
  return clamp(10 ** ((Math.min(volumeDb, VOLUME_MAX_DB) - VOLUME_MAX_DB) / CURVE_DB_PER_DECADE), 0, 1);
}

export function positionToVolumeDb(position: number): number {
  if (position <= 0) return VOLUME_MIN_DB;
  const db = CURVE_DB_PER_DECADE * Math.log10(Math.min(position, 1)) + VOLUME_MAX_DB;
  return clamp(db, VOLUME_MIN_DB, VOLUME_MAX_DB);
}

/** Rounds a volume to 0.01 dB (what a drag sends), keeping the range. */
export function roundVolumeDb(volumeDb: number): number {
  return clamp(Math.round(volumeDb * 100) / 100, VOLUME_MIN_DB, VOLUME_MAX_DB);
}

/** Rounds a pan to 0.01, keeping the range; -0 becomes 0. */
export function roundPan(pan: number): number {
  return clamp(Math.round(pan * 100) / 100, PAN_MIN, PAN_MAX) + 0;
}

/** Volume readout: "-inf dB" at the minimum, else one decimal ("0.0 dB", "-6.5 dB", "+3.0 dB"). */
export function formatVolumeDb(volumeDb: number): string {
  if (volumeDb <= VOLUME_MIN_DB) return "-inf dB";
  const rounded = Math.round(volumeDb * 10) / 10;
  if (rounded === 0) return "0.0 dB";
  return `${rounded > 0 ? "+" : ""}${rounded.toFixed(1)} dB`;
}

/** Pan readout as in Ableton Live: 50L … C … 50R. */
export function formatPan(pan: number): string {
  const units = Math.round(pan * 50);
  if (units === 0) return "C";
  return `${String(Math.abs(units))}${units < 0 ? "L" : "R"}`;
}

/** Shown when a typed volume or send level is refused. */
export const VOLUME_TEXT_HINT = "Type a level up to +6 dB, for example -6.5, or -inf for silence.";
/** Shown when a typed pan is refused. */
export const PAN_TEXT_HINT = "Type a pan from 50L to 50R, for example 25L, or C for the centre.";

/** A typed volume or send level ("-6.5", "-6,5 dB", "-inf"), or null if it is not one or is out of range. */
export function parseVolumeDb(typed: string): number | null {
  const text = normalizeNumberText(typed);
  if (/^-\s*(inf|infinity|\u221e)\s*(db)?$/i.test(text)) return VOLUME_MIN_DB;
  const match = /^([+-]?(?:\d+\.?\d*|\.\d+))\s*(?:db)?$/i.exec(text);
  const volumeDb = match === null ? Number.NaN : Number(match[1]);
  return volumeDb >= VOLUME_MIN_DB && volumeDb <= VOLUME_MAX_DB ? roundVolumeDb(volumeDb) : null;
}

/** A typed pan in the shown units ("25L", "r 10", "C", or signed: -25 is 25L), or null if it is not one. */
export function parsePan(typed: string): number | null {
  const text = normalizeNumberText(typed);
  if (/^(c|center|centre)$/i.test(text)) return 0;
  const number = "\\d+(?:[.,]\\d+)?";
  const match = new RegExp(`^(?:([lr])\\s*(${number})|(${number})\\s*([lr])|([+-]?${number}))$`, "i").exec(
    text,
  );
  if (match === null) return null;
  const units = Number((match[2] ?? match[3] ?? match[5] ?? "").replace(",", "."));
  const pan = (units / 50) * ((match[1] ?? match[4])?.toLowerCase() === "l" ? -1 : 1);
  return pan >= PAN_MIN && pan <= PAN_MAX ? roundPan(pan) : null;
}

/** Spoken pan text for aria-valuetext. */
export function describePan(pan: number): string {
  const units = Math.round(pan * 50);
  if (units === 0) return "centre";
  return `${String(Math.abs(units))} ${units < 0 ? "left" : "right"}`;
}

/** Height fraction 0..1 of a meter bar for a level in dBFS (linear in dB between floor and ceiling). */
export function meterFraction(levelDb: number): number {
  if (levelDb <= METER_FLOOR_DB) return 0;
  return clamp((levelDb - METER_FLOOR_DB) / (METER_CEILING_DB - METER_FLOOR_DB), 0, 1);
}

/** Short return labels like Ableton's: A, B, ..., Z, AA, AB, ... */
export function returnLabel(index: number): string {
  let label = "";
  let rest = index;
  do {
    label = String.fromCharCode(65 + (rest % 26)) + label;
    rest = Math.floor(rest / 26) - 1;
  } while (rest >= 0);
  return label;
}
