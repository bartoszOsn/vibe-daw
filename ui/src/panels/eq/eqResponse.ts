// Response of the built-in EQ (engine: audio::BuiltinEqPlugin, Tracktion's EqualiserPlugin): a low shelf, two peaks
// and a high shelf in series. Proved against the engine in tests/unit/EqResponseTests.cpp with test/eqResponse.test.ts
// (all sample rates) and in e2e/eqPanel.spec.ts.
import { type Biquad, highShelf, lowShelf, peakFilter } from "../biquad";

export interface EqBand {
  /** Hz. */
  frequency: number;
  /** dB. */
  gain: number;
  q: number;
}

export type EqBandId = "lowShelf" | "mid1" | "mid2" | "highShelf";

export type EqSettings = Record<EqBandId, EqBand>;

/** The filters that act. The engine leaves out a band without gain, and hears its parameters as floats. */
export function eqFilters(settings: EqSettings, sampleRate: number): Biquad[] {
  const make = { lowShelf, mid1: peakFilter, mid2: peakFilter, highShelf };
  return (["lowShelf", "mid1", "mid2", "highShelf"] as const).flatMap((id) => {
    const { frequency, gain, q } = settings[id];
    return gain === 0
      ? []
      : [make[id](sampleRate, Math.fround(frequency), Math.fround(q), Math.fround(gain))];
  });
}
