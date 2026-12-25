// T-164 AC2: the drawn filter curve against the engine's response. tests/unit/PanelCurveTests.cpp measures the engine
// and compares it with the same table: both modes, four sample rates, cutoff and resonance at their limits.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { describe, expect, it } from "vitest";
import { dbToResonance, filterResponseDb, resonanceToDb } from "../src/panels/filter/filterResponse";

interface Table {
  frequencies: number[];
  cases: {
    sampleRate: number;
    parameters: { mode: number; cutoff: number; resonance: number };
    responseDb: number[];
  }[];
}

const table = JSON.parse(
  readFileSync(resolve(import.meta.dirname, "../../tests/fixtures/filter-response.json"), "utf8"),
) as Table;

describe("T-164 AC2 the drawn filter curve", () => {
  it("is the engine's measured response within 0.5 dB, in both modes at every rate, cutoff and resonance", () => {
    expect(table.frequencies.length).toBeGreaterThanOrEqual(10);
    const seen = (value: (entry: Table["cases"][number]) => number) => new Set(table.cases.map(value));
    expect(seen(({ sampleRate }) => sampleRate)).toEqual(new Set([40000, 44100, 48000, 192000]));
    expect(seen(({ parameters }) => parameters.mode)).toEqual(new Set([0, 1]));
    expect([...seen(({ parameters }) => parameters.resonance)]).toEqual(expect.arrayContaining([0.5, 10]));
    expect([...seen(({ parameters }) => parameters.cutoff)]).toEqual(expect.arrayContaining([20, 20000]));
    // Far below the 0.5 dB of the criterion, so that a small error in the formula shows too.
    const limitDb = 0.1;
    // The table ends here: lower levels drown in the rounding of the audio's samples (DeviceMeasurement.h).
    const floorDb = -100;
    const wrong = table.cases.flatMap(({ sampleRate, parameters, responseDb }) =>
      table.frequencies.flatMap((frequency, index) => {
        const { mode, cutoff, resonance } = parameters;
        const exact =
          filterResponseDb({ highPass: mode === 1, cutoff, resonance }, sampleRate, frequency) ?? NaN;
        const drawn = Math.max(floorDb, exact);
        const engine = responseDb[index] ?? NaN;
        return Math.abs(drawn - engine) < limitDb
          ? []
          : [{ sampleRate, parameters, frequency, drawn, engine }];
      }),
    );
    expect(wrong).toEqual([]);
  });

  it("goes through the point: at the cutoff the gain is the resonance", () => {
    for (const highPass of [false, true]) {
      for (const resonance of [0.5, 1, 10]) {
        const gain = filterResponseDb({ highPass, cutoff: 1000, resonance }, 48000, 1000);
        expect(gain).toBeCloseTo(resonanceToDb(resonance), 9);
      }
    }
    expect(dbToResonance(resonanceToDb(3))).toBeCloseTo(3, 12);
  });

  it("ends at half the sample rate", () => {
    const settings = { highPass: true, cutoff: 1000, resonance: 1 };
    expect(filterResponseDb(settings, 32000, 16001)).toBeNull();
    expect(filterResponseDb(settings, 32000, 16000)).toBeCloseTo(0, 6);
  });
});
