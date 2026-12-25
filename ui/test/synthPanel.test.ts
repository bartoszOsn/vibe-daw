// T-167: the drawings of the synth's panel against the engine (tests/unit/PanelCurveTests.cpp measures it and compares it
// with the same tables), and the scale of the envelope graph.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { describe, expect, it } from "vitest";
import { drawnLevel, envelopeLevel, stageEnds, stageMs, stageWidth } from "../src/panels/envelopeShape";
import {
  envelopeCutoff,
  FILTER_KINDS,
  mixValue,
  type OscillatorSettings,
  oscillatorValue,
  shownWaves,
  synthFilterDb,
} from "../src/panels/synth/synthSound";

type Parameters = Record<string, number>;
const table = (name: string): unknown =>
  JSON.parse(readFileSync(resolve(import.meta.dirname, "../../tests/fixtures", name), "utf8"));
const oscillator = (parameters: Parameters, id: string): OscillatorSettings => ({
  waveform: parameters[`${id}Waveform`] ?? NaN,
  octave: parameters[`${id}Octave`] ?? NaN,
  detune: parameters[`${id}Detune`] ?? NaN,
  level: (parameters[`${id}Level`] ?? NaN) / 100,
});

describe("T-167 AC2 the drawn waves", () => {
  const { waves, cases } = table("synth-waves.json") as {
    waves: number[];
    cases: { parameters: Parameters; values: number[] }[];
  };

  it("are the engine's, for every waveform and for mixes with octaves and detune", () => {
    expect(new Set(cases.map(({ parameters }) => parameters["osc1Waveform"])).size).toBe(4);
    let compared = 0;
    for (const { parameters, values } of cases) {
      const both = [oscillator(parameters, "osc1"), oscillator(parameters, "osc2")];
      waves.forEach((wave, index) => {
        const [before, drawn, after] = [-0.004, 0, 0.004].map((shift) => mixValue(both, wave + shift));
        // Within a step the engine is on its way from one side to the other.
        if (Math.abs((after ?? NaN) - (before ?? NaN)) > 0.3) return;
        compared += 1;
        const what = `${JSON.stringify(parameters)} at ${String(wave)}`;
        expect(Math.abs((drawn ?? NaN) - (values[index] ?? NaN)), what).toBeLessThan(0.02);
      });
    }
    expect(compared).toBeGreaterThan(0.9 * cases.length * waves.length);
  });

  it("show a whole wave of the lowest oscillator that sounds", () => {
    const at = (octave: number, level = 1): OscillatorSettings => ({ waveform: 0, octave, detune: 0, level });
    expect(shownWaves([at(0), at(3)])).toBe(2);
    expect(shownWaves([at(-1), at(0)])).toBe(2);
    expect(shownWaves([at(-3), at(0)])).toBe(8);
    expect(shownWaves([at(-3, 0), at(0)])).toBe(2);
    expect(oscillatorValue(at(-3), 2)).toBeCloseTo(1, 9);
  });
});

describe("T-167 the drawn envelopes", () => {
  const { noteOff, times, cases } = table("synth-envelope.json") as {
    noteOff: number;
    times: number[];
    cases: { parameters: Parameters; levels: number[] }[];
  };

  it("have the engine's levels at the engine's times, also from 1 ms to 10 s and after a short note", () => {
    for (const { parameters, levels } of cases) {
      const envelope = {
        attack: parameters["ampEnvAttack"] ?? NaN,
        decay: parameters["ampEnvDecay"] ?? NaN,
        sustain: (parameters["ampEnvSustain"] ?? NaN) / 100,
        release: parameters["ampEnvRelease"] ?? NaN,
      };
      times.forEach((time, index) => {
        const drawn = envelopeLevel(envelope, noteOff * 1000, time * 1000);
        const what = `${JSON.stringify(envelope)} at ${String(time)} s`;
        expect(Math.abs(drawn - (levels[index] ?? NaN)), what).toBeLessThan(time < 0.002 ? 0.06 : 0.01);
      });
    }
  });

  it("give every stage a width from its time, and stay in the graph at the longest times", () => {
    for (const ms of [1, 1.1, 5, 250, 10_000]) expect(stageMs(stageWidth(ms))).toBeCloseTo(ms, 6);
    const longest = stageEnds({ attack: 10_000, decay: 10_000, sustain: 0.5, release: 10_000 });
    expect(longest.releaseEnd).toBeCloseTo(1, 9);
    const envelope = { attack: 1, decay: 2000, sustain: 0.4, release: 300 };
    const { attackEnd, decayEnd, holdEnd, releaseEnd } = stageEnds(envelope);
    const levels = [0, attackEnd, (attackEnd + decayEnd) / 2, decayEnd, holdEnd].map((at) =>
      drawnLevel(envelope, at),
    );
    [0, 1, 0.7, 0.4, 0.4].forEach((level, index) => expect(levels[index]).toBeCloseTo(level, 6));
    expect(drawnLevel(envelope, (holdEnd + releaseEnd) / 2)).toBeCloseTo(0.2, 6);
    expect(drawnLevel(envelope, releaseEnd + 0.01)).toBeNull();
  });
});

describe("T-167 the drawn filter curve", () => {
  const { frequencies, cases } = table("synth-filter.json") as {
    frequencies: number[];
    cases: { sampleRate: number; parameters: Parameters; responseDb: number[] }[];
  };
  const curve = (parameters: Parameters, sampleRate: number, frequency: number): number =>
    synthFilterDb(
      {
        kind: FILTER_KINDS[parameters["filterType"] ?? NaN] ?? "lowPass",
        cutoff: envelopeCutoff(parameters["filterCutoff"] ?? NaN, parameters["filterEnvAmount"] ?? NaN),
        resonance: parameters["filterResonance"] ?? NaN,
      },
      sampleRate,
      frequency,
    ) ?? NaN;

  it("is the engine's response in every mode, also moved by the envelope", () => {
    expect(cases).toHaveLength(32);
    for (const sampleRate of new Set(cases.map((entry) => entry.sampleRate))) {
      const [open, ...others] = cases.filter((entry) => entry.sampleRate === sampleRate);
      if (open === undefined) throw new Error("no reference");
      for (const { parameters, responseDb } of others)
        frequencies.forEach((frequency, index) => {
          // The engine was measured against its open filter, down to -50 dB.
          const drawn =
            curve(parameters, sampleRate, frequency) - curve(open.parameters, sampleRate, frequency);
          const off = Math.abs(Math.max(-50, drawn) - (responseDb[index] ?? NaN));
          const what = `${JSON.stringify(parameters)} at ${String(frequency)} Hz of ${String(sampleRate)}`;
          expect(off, what).toBeLessThan(0.05);
        });
    }
  });
});
