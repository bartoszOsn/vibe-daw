// Second-order filters as the engine computes them (T-163): juce::IIRCoefficients, which Tracktion's EqualiserPlugin
// uses. The engine keeps the coefficients in single precision. At low frequencies and high sample rates that changes
// the response audibly, so the rounding is part of the formula.

export interface Biquad {
  b0: number;
  b1: number;
  b2: number;
  a1: number;
  a2: number;
}

function biquad(b0: number, b1: number, b2: number, a0: number, a1: number, a2: number): Biquad {
  const scale = 1 / a0;
  return {
    b0: Math.fround(b0 * scale),
    b1: Math.fround(b1 * scale),
    b2: Math.fround(b2 * scale),
    a1: Math.fround(a1 * scale),
    a2: Math.fround(a2 * scale),
  };
}

/** Square root of the linear gain, "A" of the RBJ formulas. */
const amplitude = (gainDb: number): number => Math.fround(Math.sqrt(Math.fround(Math.pow(10, gainDb / 20))));

const angularFrequency = (sampleRate: number, frequency: number): number =>
  (2 * Math.PI * Math.max(frequency, 2)) / sampleRate;

/** juce::IIRCoefficients::makeLowShelf (direction 1) and makeHighShelf (-1), which mirror each other. */
function shelf(sampleRate: number, frequency: number, q: number, gainDb: number, direction: 1 | -1): Biquad {
  const a = amplitude(gainDb);
  const omega = angularFrequency(sampleRate, frequency);
  const cos = Math.cos(omega) * direction;
  const beta = (Math.sin(omega) * Math.fround(Math.sqrt(a))) / q;
  return biquad(
    a * (a + 1 - (a - 1) * cos + beta),
    direction * a * 2 * (a - 1 - (a + 1) * cos),
    a * (a + 1 - (a - 1) * cos - beta),
    a + 1 + (a - 1) * cos + beta,
    direction * -2 * (a - 1 + (a + 1) * cos),
    a + 1 + (a - 1) * cos - beta,
  );
}

export const lowShelf = (sampleRate: number, frequency: number, q: number, gainDb: number): Biquad =>
  shelf(sampleRate, frequency, q, gainDb, 1);

export const highShelf = (sampleRate: number, frequency: number, q: number, gainDb: number): Biquad =>
  shelf(sampleRate, frequency, q, gainDb, -1);

/** juce::IIRCoefficients::makePeakFilter. */
export function peakFilter(sampleRate: number, frequency: number, q: number, gainDb: number): Biquad {
  const a = amplitude(gainDb);
  const omega = angularFrequency(sampleRate, frequency);
  const alpha = (0.5 * Math.sin(omega)) / q;
  const cos2 = -2 * Math.cos(omega);
  return biquad(1 + alpha * a, cos2, 1 - alpha * a, 1 + alpha / a, cos2, 1 - alpha / a);
}

/** Gain in dB of filters in series at `frequency`; null above half the sample rate, where there is no signal. */
export function responseDb(filters: readonly Biquad[], sampleRate: number, frequency: number): number | null {
  if (frequency > sampleRate / 2) return null;
  const omega = (2 * Math.PI * frequency) / sampleRate;
  const [cos1, sin1, cos2, sin2] = [
    Math.cos(omega),
    Math.sin(omega),
    Math.cos(2 * omega),
    Math.sin(2 * omega),
  ];
  const power = (c0: number, c1: number, c2: number): number =>
    (c0 + c1 * cos1 + c2 * cos2) ** 2 + (c1 * sin1 + c2 * sin2) ** 2;
  let db = 0;
  for (const { b0, b1, b2, a1, a2 } of filters) {
    db += 10 * Math.log10(power(b0, b1, b2) / power(1, a1, a2));
  }
  return db;
}
