// The static curve of the built-in compressor (engine: audio::BuiltinCompressorPlugin), T-164: a hard knee at the
// threshold, in dB, on the louder channel's peak; the make-up gain comes after it. Proved against the engine in
// tests/unit/PanelCurveTests.cpp with test/compressorCurve.test.ts.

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

/** The ratio whose curve goes through `outputDb` at `inputDb`; Infinity where no ratio compresses as much. */
export function ratioThrough(
  { threshold, makeup }: Pick<CompressorSettings, "threshold" | "makeup">,
  inputDb: number,
  outputDb: number,
): number {
  const over = outputDb - makeup - threshold;
  return over <= 0 ? Infinity : (inputDb - threshold) / over;
}
