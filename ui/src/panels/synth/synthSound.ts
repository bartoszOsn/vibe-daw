// What the built-in synth does (engine: audio::BuiltinSynthPlugin), for the drawings of its panel (T-167): the waves in
// front of the filter and the filter's response. The envelopes are in ../envelopeShape. Proved against the engine in
// tests/unit/PanelCurveTests.cpp with test/synthPanel.test.ts.
import { type FilterKind, stateVariableDb } from "../filter/filterResponse";

export interface OscillatorSettings {
  /** Index of the engine's waveforms: sine, triangle, saw, square. */
  waveform: number;
  /** Whole octaves. */
  octave: number;
  /** Cents. */
  detune: number;
  /** 0..1. */
  level: number;
}

/** Waves of the oscillator per wave of the played note. */
export const pitchRatio = ({ octave, detune }: OscillatorSettings): number => 2 ** (octave + detune / 1200);

/** The ideal waveforms at phase 0..1. The engine rounds their edges and corners a little, against aliasing. */
const WAVEFORMS: readonly ((phase: number) => number)[] = [
  (phase) => Math.sin(2 * Math.PI * phase),
  (phase) => 1 - 4 * Math.abs(((phase + 0.25) % 1) - 0.5),
  (phase) => 2 * phase - 1,
  (phase) => (phase < 0.5 ? 1 : -1),
];

/** Value of an oscillator, with its level, `waves` waves of the played note after the note's start. */
export function oscillatorValue(oscillator: OscillatorSettings, waves: number): number {
  const phase = (waves * pitchRatio(oscillator)) % 1;
  return oscillator.level * (WAVEFORMS[oscillator.waveform]?.(phase) ?? 0);
}

/** What the oscillators send into the filter together, without the noise. */
export const mixValue = (oscillators: readonly OscillatorSettings[], waves: number): number =>
  oscillators.reduce((sum, oscillator) => sum + oscillatorValue(oscillator, waves), 0);

/** How many waves of the played note the drawing shows: two, or more so that one wave of the lowest oscillator fits. */
export function shownWaves(oscillators: readonly OscillatorSettings[]): number {
  const lowest = Math.min(0, ...oscillators.map(({ octave, level }) => (level > 0 ? octave : 0)));
  return Math.max(2, 2 ** -lowest);
}

export const FILTER_KINDS: readonly FilterKind[] = ["lowPass", "highPass", "bandPass"];

export interface SynthFilterSettings {
  kind: FilterKind;
  /** Hz. */
  cutoff: number;
  /** Q; at 0.707 the engine's filter has exactly no peak. */
  resonance: number;
}

/** The cutoff when the filter envelope is at its top. */
export const envelopeCutoff = (cutoff: number, amount: number): number => cutoff * 2 ** amount;

/** Gain in dB at `frequency`; null above half the sample rate. It is the filter effect's filter, plus the band-pass, with
    another limit for the cutoff. */
export function synthFilterDb(
  { kind, cutoff, resonance }: SynthFilterSettings,
  sampleRate: number,
  frequency: number,
): number | null {
  const limited = Math.min(0.45 * sampleRate, Math.max(10, cutoff));
  return stateVariableDb(kind, limited, (Math.SQRT2 * 0.707) / resonance, sampleRate, frequency);
}
