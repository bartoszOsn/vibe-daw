// The delay that the built-in chorus gives the sound (engine: audio::BuiltinChorusPlugin), T-165. Proved against the
// engine in tests/unit/PanelCurveTests.cpp with test/timeEffects.test.ts.

export interface ChorusSettings {
  /** Waves per second, Hz. */
  rate: number;
  /** ms. */
  depth: number;
}

/** The shortest delay in ms; the depth adds to it. */
export const BASE_DELAY_MS = 10;

/** Delay in ms at `ms` after the start of the wave. The right channel is a quarter of a wave ahead. */
export function chorusDelayMs({ rate, depth }: ChorusSettings, ms: number, right: boolean): number {
  const phase = 2 * Math.PI * ((rate * ms) / 1000 + (right ? 0.25 : 0));
  return BASE_DELAY_MS + (depth * (1 + Math.sin(phase))) / 2;
}

/** The second top of the left wave: a quarter of a wave after its second start. */
const POINT_WAVES = 1.25;
export const pointMs = (rate: number): number => (POINT_WAVES * 1000) / rate;
export const rateOfPoint = (ms: number): number => (POINT_WAVES * 1000) / ms;
