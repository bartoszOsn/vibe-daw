// T-163 AC1: the drawn EQ curve against the engine's response. tests/unit/EqResponseTests.cpp measures the engine and
// compares it with the same table, at four sample rates, with bands at the limits of their ranges and near half the
// sample rate.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { describe, expect, it } from "vitest";
import { responseDb } from "../src/panels/biquad";
import { type EqBandId, eqFilters, type EqSettings } from "../src/panels/eq/eqResponse";

interface Table {
  frequencies: number[];
  cases: { sampleRate: number; parameters: Record<string, number>; responseDb: number[] }[];
}

const table = JSON.parse(
  readFileSync(resolve(import.meta.dirname, "../../tests/fixtures/eq-response.json"), "utf8"),
) as Table;

function settingsOf(parameters: Record<string, number>): EqSettings {
  const band = (id: EqBandId) => ({
    frequency: parameters[`${id}Freq`] ?? NaN,
    gain: parameters[`${id}Gain`] ?? NaN,
    q: parameters[`${id}Q`] ?? NaN,
  });
  return { lowShelf: band("lowShelf"), mid1: band("mid1"), mid2: band("mid2"), highShelf: band("highShelf") };
}

describe("T-163 AC1 the drawn EQ curve", () => {
  it("is the engine's measured response within 0.5 dB, at every measured rate and frequency", () => {
    expect(table.frequencies.length).toBeGreaterThanOrEqual(10);
    expect(new Set(table.cases.map(({ sampleRate }) => sampleRate))).toEqual(
      new Set([44100, 48000, 96000, 192000]),
    );
    // Far below the 0.5 dB of the criterion, so that a small error in a formula shows too.
    const limitDb = 0.1;
    const wrong = table.cases.flatMap(({ sampleRate, parameters, responseDb: measured }) => {
      const filters = eqFilters(settingsOf(parameters), sampleRate);
      return table.frequencies.flatMap((frequency, index) => {
        const drawn = responseDb(filters, sampleRate, frequency) ?? NaN;
        const engine = measured[index] ?? NaN;
        return Math.abs(drawn - engine) < limitDb
          ? []
          : [{ sampleRate, parameters, frequency, drawn, engine }];
      });
    });
    expect(wrong).toEqual([]);
  });

  it("is flat without gain, and ends at half the sample rate", () => {
    const flat = { frequency: 1000, gain: 0, q: 1 };
    const settings = { lowShelf: flat, mid1: flat, mid2: flat, highShelf: flat };
    expect(eqFilters(settings, 48000)).toEqual([]);
    expect(responseDb([], 48000, 1000)).toBe(0);
    expect(responseDb([], 32000, 16001)).toBeNull();
  });
});
