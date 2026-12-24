// T-163: axes, drag scales and curves of the device graphs.
import { describe, expect, it } from "vitest";
import {
  curvePath,
  decibelAxis,
  frequencyAxis,
  linearAxis,
  parameterScale,
  roundFrequency,
  roundToStep,
} from "../src/panels/graphAxis";

describe("T-163 graph axes", () => {
  it("converts both ways", () => {
    expect(frequencyAxis.toPosition(20)).toBe(0);
    expect(frequencyAxis.toPosition(20000)).toBeCloseTo(1, 12);
    expect(frequencyAxis.toPosition(200)).toBeCloseTo(1 / 3, 12);
    expect(frequencyAxis.toValue(frequencyAxis.toPosition(440))).toBeCloseTo(440, 9);
    expect(linearAxis(-10, 30).toValue(0.25)).toBe(0);
  });

  it("labels decibels with a sign", () => {
    const labels = decibelAxis(-23, 23, 10, true).ticks.map(({ label }) => label);
    expect(labels).toEqual(["\u221220", "\u221210", "0", "+10", "+20"]);
  });

  it("rounds dragged values and keeps them within the parameter", () => {
    const scale = parameterScale(linearAxis(-23, 23), { minValue: -20, maxValue: 20 }, (value) =>
      roundToStep(value, 0.1),
    );
    expect(scale.toValue(0.5)).toBe(0);
    expect(scale.toValue(0.571)).toBe(3.3);
    expect(scale.toValue(0)).toBe(-20);
    expect(scale.toValue(1)).toBe(20);
    expect([roundFrequency(1037.26), roundFrequency(62.3456)]).toEqual([1037, 62.35]);
  });

  it("draws a curve with gaps, up to the right edge", () => {
    const axis = linearAxis(0, 4);
    const unit = linearAxis(0, 1);
    expect(curvePath(axis, unit, 4, 10, (x) => (x === 2 ? null : 0.5))).toBe(
      "M0.0 5.00L1.0 5.00M3.0 5.00L4.0 5.00",
    );
    expect(curvePath(axis, unit, 1.5, 10, () => 1000)).toBe("M0.0 -10.00L1.0 -10.00L1.5 -10.00");
  });
});
