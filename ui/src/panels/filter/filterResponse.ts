// Response of the built-in filter (engine: audio::BuiltinFilterPlugin), T-164: a state-variable filter of 12 dB per
// octave with trapezoidal integrators. That is the analog filter 1 / (s^2 + k s + 1) (low-pass) or
// s^2 / (s^2 + k s + 1) (high-pass), k = 1 / resonance, with its frequencies bent by a tangent so that the cutoff
// stays in place. The engine computes it in double precision, so nothing is rounded here (unlike the EQ, biquad.ts).
// Proved against the engine in tests/unit/PanelCurveTests.cpp with test/filterResponse.test.ts.

export interface FilterSettings {
  highPass: boolean;
  /** Hz. */
  cutoff: number;
  /** Q: also the gain at the cutoff, as a factor. */
  resonance: number;
}

export type FilterKind = "lowPass" | "highPass" | "bandPass";

/** Gain in dB at `frequency` of such a filter; the band-pass is k s / (s^2 + k s + 1). `damping` is k, `cutoff` the one
    the engine uses, within its limits. Null above half the sample rate, where there is no signal. */
export function stateVariableDb(
  kind: FilterKind,
  cutoff: number,
  damping: number,
  sampleRate: number,
  frequency: number,
): number | null {
  if (frequency > sampleRate / 2) return null;
  const bent = (hz: number): number => Math.tan((Math.PI * hz) / sampleRate);
  const ratio = bent(frequency) / bent(cutoff);
  const poles = 10 * Math.log10((1 - ratio ** 2) ** 2 + (damping * ratio) ** 2);
  const passed = { lowPass: 1, highPass: ratio ** 2, bandPass: damping * ratio }[kind];
  return 20 * Math.log10(passed) - poles;
}

/** Gain in dB of the filter effect at `frequency`; null above half the sample rate. */
export function filterResponseDb(
  { highPass, cutoff, resonance }: FilterSettings,
  sampleRate: number,
  frequency: number,
): number | null {
  const limited = Math.min(0.49 * sampleRate, Math.max(20, cutoff));
  const damping = 1 / Math.max(0.5, resonance);
  return stateVariableDb(highPass ? "highPass" : "lowPass", limited, damping, sampleRate, frequency);
}

/** The gain at the cutoff in dB, where the point of the graph stands, and the resonance for it. */
export const resonanceToDb = (resonance: number): number => 20 * Math.log10(resonance);
export const dbToResonance = (gainDb: number): number => 10 ** (gainDb / 20);
