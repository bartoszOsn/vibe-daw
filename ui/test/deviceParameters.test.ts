// T-054: device parameter control helpers - snapping, steps, reset value, preview text and the order of
// parameter lists used for pending values.
import type { DeviceParameter } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import {
  defaultOf,
  discretePositions,
  narrowNumber,
  ParameterClock,
  parameterPageStep,
  parameterStep,
  previewText,
  snapNormalized,
} from "../src/devices/parameterModel";

const parameter = (fields: Partial<DeviceParameter> = {}): DeviceParameter => ({
  id: "gainDb",
  name: "Gain",
  type: "continuous",
  normalized: 0.5,
  text: "-24.0 dB",
  unit: "dB",
  ...fields,
});

describe("T-054 parameter positions", () => {
  it("clamps continuous positions to 0..1 and keeps them exact", () => {
    expect(snapNormalized(-0.2, parameter())).toBe(0);
    expect(snapNormalized(1.7, parameter())).toBe(1);
    expect(snapNormalized(60 / 72, parameter())).toBe(60 / 72);
    expect(snapNormalized(Number.NaN, parameter())).toBe(0);
  });

  it("snaps discrete parameters to their positions", () => {
    const toggle = parameter({ steps: 2 });
    expect(discretePositions(toggle)).toBe(2);
    expect(snapNormalized(0.4, toggle)).toBe(0);
    expect(snapNormalized(0.6, toggle)).toBe(1);
    const fiveWay = parameter({ steps: 5 });
    expect(snapNormalized(0.3, fiveWay)).toBe(0.25);
    expect(discretePositions(parameter({ steps: 1 }))).toBeNull();
  });

  it("steps one position for discrete parameters and 1 % (0.1 % fine) for continuous ones", () => {
    expect(parameterStep(parameter(), false)).toBe(0.01);
    expect(parameterStep(parameter(), true)).toBe(0.001);
    expect(parameterStep(parameter({ steps: 5 }), true)).toBe(0.25);
    expect(parameterPageStep(parameter())).toBe(0.1);
    expect(parameterPageStep(parameter({ steps: 3 }))).toBe(0.5);
    expect(parameterPageStep(parameter({ steps: 101 }))).toBe(0.1);
  });

  it("resets to the device's default and has no reset without one", () => {
    expect(defaultOf(parameter({ defaultNormalized: 60 / 72 }))).toBeCloseTo(60 / 72, 6);
    expect(defaultOf(parameter({ defaultNormalized: 0.4, steps: 2 }))).toBe(0);
    expect(defaultOf(parameter())).toBeNull();
  });

  it("previews a gesture as a percentage of the range", () => {
    expect(previewText(0.5)).toBe("50.0 %");
    expect(previewText(1)).toBe("100.0 %");
  });
});

describe("T-054 ParameterClock", () => {
  it("tells whether a parameter came with a list requested after a clock reading", () => {
    const clock = new ParameterClock();
    const before = clock.issue();
    const answeredAt = clock.now();
    const after = clock.issue();
    const old = [parameter()];
    const fresh = [parameter()];
    clock.answered(old, before);
    clock.answered(fresh, after);
    expect(clock.isNewer(old[0] as object, answeredAt)).toBe(false);
    expect(clock.isNewer(fresh[0] as object, answeredAt)).toBe(true);
    expect(clock.isNewer(parameter(), answeredAt)).toBeNull();
  });
});

describe("T-167 numbers in a narrow place", () => {
  it("have no unit, one decimal at most, and none from 1000 on", () => {
    expect(narrowNumber("5.0 ms", "ms")).toBe("5.0");
    expect(narrowNumber("81.17647 %", "%")).toBe("81.2");
    expect(narrowNumber("99.98 %", "%")).toBe("100");
    expect(narrowNumber("-100.0 cents", "cents")).toBe("-100.0");
    expect(narrowNumber("10000.0 ms", "ms")).toBe("10000");
    expect(narrowNumber("0.70", "")).toBe("0.7");
    expect(narrowNumber("Off", "ms")).toBe("Off");
  });
});
