// T-165: the drawings of delay, reverb and chorus against the engine (tests/unit/PanelCurveTests.cpp measures it and
// compares it with the same tables), the time axes, and the steps of keys and wheel.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { describe, expect, it } from "vitest";
import { chorusDelayMs, type ChorusSettings, pointMs, rateOfPoint } from "../src/panels/chorus/chorusWave";
import { rhythmTicks } from "../src/panels/delay/DelayPanel";
import {
  delayMs,
  nearestNote,
  NOTE_VALUES,
  noteBeats,
  notesByLength,
  noteStep,
  repeatDb,
} from "../src/panels/delay/delayRepeats";
import { factorStep } from "../src/panels/graphAxis";
import { dampingFor, decayDb, decayMs, HIGH_HZ, LOW_HZ, sizeFor } from "../src/panels/reverb/reverbDecay";
import { formatTime, timeAxis } from "../src/panels/timeAxis";

const table = (name: string): unknown =>
  JSON.parse(readFileSync(resolve(import.meta.dirname, "../../tests/fixtures", name), "utf8"));

describe("T-165 AC1 the drawn repeats of the delay", () => {
  const { cases } = table("delay-repeats.json") as {
    cases: {
      bpm: number;
      parameters: { time: number; sync: number; noteValue: number; feedback: number; mix: number };
      timesAndLevels: number[];
    }[];
  };

  it("stand at the engine's times and levels, for every note value and at several tempos", () => {
    expect(new Set(cases.map(({ parameters }) => parameters.noteValue)).size).toBe(NOTE_VALUES);
    for (const { bpm, parameters, timesAndLevels } of cases) {
      const settings = { ...parameters, synced: parameters.sync === 1 };
      const drawn = [0, 1, 2].flatMap((repeat) => [
        repeat * delayMs(settings, bpm),
        repeatDb(settings, repeat),
      ]);
      expect(timesAndLevels).toHaveLength(6);
      timesAndLevels.forEach((engine, index) => {
        const what = `${JSON.stringify(parameters)} at ${String(bpm)} BPM, value ${String(index)}`;
        expect(Math.abs((drawn[index] ?? NaN) - engine), what).toBeLessThan(0.02);
      });
    }
  });

  it("steps through the note values by their length and finds the nearest one to a time", () => {
    expect(notesByLength.map(noteBeats)).toEqual([...notesByLength.map(noteBeats)].sort((a, b) => a - b));
    expect(noteStep(9, 1)).toBe(8); // 1/8 to 1/4 triplet
    expect(noteStep(9, -1)).toBe(13); // 1/16 dotted
    expect([noteStep(1, 1), noteStep(17, -8)]).toEqual([1, 17]);
    for (let note = 0; note < NOTE_VALUES; note += 1) {
      expect(nearestNote((noteBeats(note) * 60000) / 97, 97)).toBe(note);
    }
  });

  it("has a rhythm grid at the tempo, whose labels name the note and its time", () => {
    const labelled = rhythmTicks(1000, 120).filter(({ label }) => label !== undefined);
    expect(labelled.map(({ value, label }) => [value, label])).toEqual([
      [0, "0"],
      [250, "1/8 \u00b7 250 ms"],
      [500, "1/4 \u00b7 500 ms"],
      [750, "3/8 \u00b7 750 ms"],
    ]);
    expect(rhythmTicks(1000, 90).find(({ value }) => value > 600)?.label).toBe("1/4 \u00b7 666.7 ms");
    for (const length of [20, 200, 5000, 100_000])
      for (const bpm of [20, 137, 999]) {
        const labels = rhythmTicks(length, bpm).filter(({ label }) => label !== undefined).length - 1;
        expect(labels, `${String(length)} ms at ${String(bpm)} BPM`).toBeGreaterThanOrEqual(2);
        expect(labels).toBeLessThanOrEqual(4);
      }
  });
});

describe("T-165 the drawn decay of the reverb", () => {
  const { times, cases } = table("reverb-decay.json") as {
    times: number[];
    cases: {
      sampleRate: number;
      parameters: { size: number; damping: number };
      band: "low" | "high";
      decayDb: number[];
    }[];
  };

  it("falls as the engine's low and high frequencies do, at two sample rates", () => {
    const wrong = cases.flatMap(({ sampleRate, parameters, band, decayDb: engine }) => {
      const at = (seconds: number): number =>
        decayDb(parameters, band === "low" ? LOW_HZ : HIGH_HZ, sampleRate, seconds * 1000);
      return times.flatMap((time, index) => {
        const measured = engine[index] ?? NaN;
        const drawn = at(time) - at(times[0] ?? NaN);
        // The reverb of a click swells and fades by a few dB around its decay, where its echoes meet.
        const off = Math.abs(drawn - measured);
        return measured <= -60 || off < 3 + Math.abs(measured) * 0.03
          ? []
          : [{ sampleRate, ...parameters, band, time, drawn, measured }];
      });
    });
    expect(cases.length).toBe(24);
    expect(wrong).toEqual([]);
  });

  it("is longer with more size, and with more damping shorter only for high frequencies", () => {
    const ms = (size: number, damping: number, hz: number): number =>
      decayMs({ size, damping }, hz, 48000, -60);
    expect(ms(80, 50, LOW_HZ)).toBeGreaterThan(1.5 * ms(40, 50, LOW_HZ));
    expect(ms(50, 100, HIGH_HZ)).toBeLessThan(0.6 * ms(50, 0, HIGH_HZ));
    expect(ms(50, 100, LOW_HZ)).toBeGreaterThan(0.97 * ms(50, 0, LOW_HZ));
  });

  it("finds the size and the damping of a point again", () => {
    for (const size of [0, 1, 37, 99, 100])
      for (const damping of [0, 50, 100]) {
        const settings = { size, damping };
        const point = (hz: number, db: number): number => decayMs(settings, hz, 48000, db);
        expect(sizeFor(damping, 48000, -60, point(LOW_HZ, -60))).toBeCloseTo(size, 3);
        expect(dampingFor(size, 48000, -30, point(HIGH_HZ, -30))).toBeCloseTo(damping, 3);
      }
    expect(sizeFor(50, 48000, -60, 1)).toBeCloseTo(0, 6);
    expect(sizeFor(50, 48000, -60, 1e6)).toBeCloseTo(100, 6);
  });
});

describe("T-165 the drawn wave of the chorus", () => {
  const { times, cases } = table("chorus-delay.json") as {
    times: number[];
    cases: { parameters: ChorusSettings; right: boolean; delayMs: number[] }[];
  };

  /** A render runs 47 blocks of 512 samples before its first sample, and the wave with it. */
  const LEAD_MS = (47 * 512) / 48;

  it("is the engine's delay in both channels, apart from the moment when the wave began", () => {
    expect(cases.length).toBe(10);
    for (const { parameters, right, delayMs: engine } of cases)
      times.forEach((time, index) => {
        const drawn = chorusDelayMs(parameters, time * 1000 + LEAD_MS, right);
        expect(Math.abs(drawn - (engine[index] ?? NaN)), `${JSON.stringify(parameters)}`).toBeLessThan(0.01);
      });
  });

  it("has its point on a top of the left wave", () => {
    const settings = { rate: 0.8, depth: 3 };
    expect(chorusDelayMs(settings, pointMs(0.8), false)).toBeCloseTo(13, 9);
    expect(rateOfPoint(pointMs(0.37))).toBeCloseTo(0.37, 9);
  });
});

describe("T-165 time axes and steps", () => {
  it("label a few round times", () => {
    const labels = (length: number) => timeAxis(length).ticks.map(({ label }) => label);
    expect(labels(1000)).toEqual(["0", "200 ms", "400 ms", "600 ms", "800 ms"]);
    expect(labels(5000)).toEqual(["0", "1 s", "2 s", "3 s", "4 s"]);
    expect(labels(1500)).toEqual(["0", "500 ms", "1 s"]);
    expect([formatTime(333.333), formatTime(1283), formatTime(12_000)]).toEqual([
      "333.3 ms",
      "1.28 s",
      "12 s",
    ]);
  });

  it("moves small values by the smallest step at least, and larger ones as before", () => {
    const rate = factorStep(0.01);
    expect([rate(0.05, 1, false), rate(0.05, -1, false), rate(0.8, 1, true)]).toEqual([0.06, 0.04, 0.81]);
    expect([rate(4, 1, false), rate(4, -8, false)]).toEqual([4.36, 2]);
  });
});
