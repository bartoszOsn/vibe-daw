// The static curve of the built-in compressor (engine: audio::BuiltinCompressorPlugin), T-164: a hard knee at the
// threshold, in dB, on the louder channel's peak; the make-up gain comes after it. Proved against the engine in
// tests/unit/PanelCurveTests.cpp with test/compressorCurve.test.ts.
import type { ValueScale } from "../../controls/useValueDrag";

export interface CompressorSettings {
  /** dBFS. */
  threshold: number;
  /** n of n:1. */
  ratio: number;
  /** dB. */
  makeup: number;
}

/** Output level in dBFS for a steady input level. */
export function compressorOutputDb(
  { threshold, ratio, makeup }: CompressorSettings,
  inputDb: number,
): number {
  const over = Math.max(0, inputDb - threshold);
  return inputDb - over * (1 - 1 / Math.max(1, ratio)) + makeup;
}

/** The drag of the ratio: every doubling takes the same way, down for more. The way of the point itself is no use for
    it: at a high threshold the whole range is a few pixels, and at any threshold the high ratios lie close together. */
export function ratioDragScale(maxRatio: number): ValueScale {
  const range = Math.log(maxRatio);
  return {
    toPosition: (ratio) => 1 - Math.log(Math.max(1, ratio)) / range,
    toValue: (position) => Math.exp((1 - position) * range),
  };
}
