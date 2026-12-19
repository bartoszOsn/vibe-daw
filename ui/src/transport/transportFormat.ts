// Formatting and parsing for the transport bar fields (T-032). Positions are in beats (quarter notes,
// ADR-030); the bar grid comes from the time signature (see arrangement/timeline.ts).
import type { TimeSignature } from "@vibe-daw/schema";
import { beatsPerBar, beatsPerTick } from "../arrangement/timeline";

/** Tempo range accepted by transport.setTempo (ADR-030). */
export const tempoLimits = { min: 20, max: 999 } as const;
/** Denominators accepted by transport.setTimeSignature; numerator 1..32. */
const DENOMINATORS = [1, 2, 4, 8, 16, 32] as const;
/** Tolerance so a position like 7.9999999 (float maths in the engine) shows as 3.1.1, not 2.4.4. */
const EPSILON = 1e-6;
const SIXTEENTH = 0.25;

/**
 * Position as Ableton's "bars.beats.sixteenths" (all 1-based): the bar, the beat (one tick of the
 * denominator's note value, e.g. an eighth in 6/8) and the sixteenth within that beat.
 */
export function formatBarsBeatsSixteenths(position: number, signature: TimeSignature): string {
  const beats = Math.max(0, position) + EPSILON;
  const barLength = beatsPerBar(signature);
  const tickLength = beatsPerTick(signature);
  const bar = Math.floor(beats / barLength);
  const inBar = beats - bar * barLength;
  const tick = Math.min(signature.numerator - 1, Math.floor(inBar / tickLength));
  const inTick = Math.max(0, inBar - tick * tickLength);
  const sixteenth = Math.floor(inTick / SIXTEENTH);
  return `${String(bar + 1)}.${String(tick + 1)}.${String(sixteenth + 1)}`;
}

export function formatTempo(tempoBpm: number): string {
  return tempoBpm.toFixed(2);
}

/** Parses a tempo entry ("100", "128.5", "99,5"); null if it is not a number in the allowed range. */
export function parseTempo(text: string): number | null {
  const trimmed = text.trim().replace(",", ".");
  if (!/^\d+(\.\d*)?$|^\.\d+$/.test(trimmed)) return null;
  const value = Number(trimmed);
  if (!Number.isFinite(value) || value < tempoLimits.min || value > tempoLimits.max) return null;
  return value;
}

export function formatTimeSignature(signature: TimeSignature): string {
  return `${String(signature.numerator)}/${String(signature.denominator)}`;
}

/** Parses "3/4" (spaces allowed); null unless numerator is 1..32 and denominator 1, 2, 4, 8, 16 or 32. */
export function parseTimeSignature(text: string): TimeSignature | null {
  const match = /^\s*(\d{1,2})\s*\/\s*(\d{1,2})\s*$/.exec(text);
  if (match?.[1] === undefined || match[2] === undefined) return null;
  const numerator = Number(match[1]);
  const denominator = Number(match[2]);
  if (numerator < 1 || numerator > 32) return null;
  if (!(DENOMINATORS as readonly number[]).includes(denominator)) return null;
  return { numerator, denominator };
}
