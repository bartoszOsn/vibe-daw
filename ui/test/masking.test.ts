// T-150: the masking of the EQ panel is the one of analysis.masking (tests/unit/MaskingTests.cpp writes the table).
import { readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import {
  maskedAreas,
  maskingLevels,
  maskingOverlap,
  maskingProminence,
  MaskingReference,
  type MaskedArea,
  type MaskingInput,
} from "../src/panels/masking";

interface TableCase {
  name: string;
  a: number[];
  b: number[];
  /** Both tracks were this much louder, `secondsAgo` before. */
  louderDb: number;
  secondsAgo: number;
  overlap: number[];
  areas: MaskedArea[];
}

const { cases } = JSON.parse(
  readFileSync(new URL("../../tests/fixtures/masking-table.json", import.meta.url), "utf8"),
) as { cases: TableCase[] };

function inputOf(spectrum: number[], { louderDb, secondsAgo }: TableCase): MaskingInput {
  const reference = new MaskingReference();
  reference.update(maskingLevels(spectrum.map((level) => level + louderDb)), 0);
  const levels = maskingLevels(spectrum);
  return { levels, prominence: maskingProminence(levels, reference.update(levels, secondsAgo)) };
}

describe("T-150 masking for the EQ panel", () => {
  it.each(cases)("T-150 the panel finds what the engine finds: $name", (entry) => {
    const overlap = maskingOverlap(inputOf(entry.a, entry), inputOf(entry.b, entry));
    expect(overlap).toHaveLength(entry.overlap.length);
    overlap.forEach((value, bin) => {
      expect(value, `bin ${String(bin)}`).toBeCloseTo(entry.overlap[bin] ?? NaN, 2);
    });
    const areas = maskedAreas(overlap);
    expect(areas).toHaveLength(entry.areas.length);
    areas.forEach((area, index) => {
      expect(area.lowHz).toBeCloseTo(entry.areas[index]?.lowHz ?? NaN, 0);
      expect(area.highHz).toBeCloseTo(entry.areas[index]?.highHz ?? NaN, 0);
    });
  });

  it("T-150 two tracks that share 200-400 Hz are marked there, and not after a cut", () => {
    const [shared, cut] = ["shared 200-400 Hz", "after a cut of 12 dB"].map((name) =>
      cases.find((entry) => entry.name === name),
    );
    expect(shared?.areas).toHaveLength(1);
    const { lowHz = 0, highHz = 0 } = shared?.areas[0] ?? {};
    // Within a sixth of an octave: the sounds of the table do not end abruptly.
    expect(Math.abs(Math.log2(lowHz / 200))).toBeLessThan(1 / 6);
    expect(Math.abs(Math.log2(highHz / 400))).toBeLessThan(1 / 6);
    expect(cut?.areas).toEqual([]);
  });
});
