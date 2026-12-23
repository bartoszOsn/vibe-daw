// Mixer value scales and formatting for the track header mixer controls (T-055). Ranges and meanings come
// from the command schema (mixer.setVolume, mixer.setPan, MixerMeters, ADR-057/059).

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
