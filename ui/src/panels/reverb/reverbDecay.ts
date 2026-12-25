// How fast the built-in reverb dies away (engine: audio::BuiltinReverbPlugin, i.e. juce::Reverb), T-165. Its sound comes
// from eight comb filters: echoes of 25 to 37 ms that lose the factor `feedback` (from the size) on every round, and
// high frequencies a little more, in a one-pole low-pass filter (from the damping). The curve is the sum of the energy of
// the eight. Left out: the single echoes, the all-pass filters behind them, which only blur the sound over some 50 ms, and
// the 25 ms before the first echo. Proved against the engine in tests/unit/PanelCurveTests.cpp with test/timeEffects.test.ts.

export interface ReverbSettings {
  /** 0..100 %. */
  size: number;
  /** 0..100 %. */
  damping: number;
}

/** Lengths of the combs in samples at 44.1 kHz; the engine scales them with the sample rate. */
const COMBS = [1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617];
const COMB_RATE = 44100;

/** What the two curves of the panel show, in Hz. The damping hardly reaches the low one. */
export const LOW_HZ = 200;
export const HIGH_HZ = 5000;

/** The factor that is left of a frequency after one round through a comb. */
function roundGain({ size, damping }: ReverbSettings, hz: number, sampleRate: number): number {
  const feedback = 0.7 + 0.28 * (size / 100);
  // The filter counts in samples, so at a higher sample rate the same damping takes away less.
  const damp = 0.4 * (damping / 100);
  const turn = Math.cos((2 * Math.PI * hz) / sampleRate);
  return (feedback * (1 - damp)) / Math.sqrt(1 - 2 * damp * turn + damp * damp);
}

/** Level in dB of the reverb at `ms` after its beginning, against the beginning. */
export function decayDb(settings: ReverbSettings, hz: number, sampleRate: number, ms: number): number {
  const lossDb = 20 * Math.log10(roundGain(settings, hz, sampleRate));
  let [energy, start] = [0, 0];
  for (const samples of COMBS) {
    const seconds = samples / COMB_RATE;
    // A short comb sends its echoes more often.
    start += 1 / seconds;
    energy += 10 ** ((lossDb * (ms / 1000)) / seconds / 10) / seconds;
  }
  return 10 * Math.log10(energy / start);
}

/** The argument between `low` and `high` at which a function that only falls reaches `target`. */
function solveFalling(valueAt: (x: number) => number, target: number, low: number, high: number): number {
  let [from, to] = [low, high];
  for (let i = 0; i < 40; i += 1) {
    const middle = (from + to) / 2;
    if (valueAt(middle) > target) from = middle;
    else to = middle;
  }
  return (from + to) / 2;
}

/** Longer than any decay to -60 dB (size 100 %: about 12 s). */
const LIMIT_MS = 30_000;

/** The time in ms until a frequency has fallen by `db` (below 0). */
export const decayMs = (settings: ReverbSettings, hz: number, sampleRate: number, db: number): number =>
  solveFalling((ms) => decayDb(settings, hz, sampleRate, ms), db, 0, LIMIT_MS);

/** The size at which the low frequencies fall by `db` in `ms`. */
export const sizeFor = (damping: number, sampleRate: number, db: number, ms: number): number =>
  solveFalling((size) => -decayDb({ size, damping }, LOW_HZ, sampleRate, ms), -db, 0, 100);

/** The damping at which the high frequencies fall by `db` in `ms`. */
export const dampingFor = (size: number, sampleRate: number, db: number, ms: number): number =>
  solveFalling((damping) => decayDb({ size, damping }, HIGH_HZ, sampleRate, ms), db, 0, 100);
