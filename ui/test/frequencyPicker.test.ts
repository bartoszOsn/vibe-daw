// T-162: the frequencies of notes, the notes a control can reach, and the frequency a parameter shows.
import { describe, expect, it } from "vitest";
import { frequencyOfPitch, nearestPitch, pitchesBetween } from "../src/controls/pitchFrequency";
import { frequencyInHz } from "../src/devices/parameterModel";
import { noteName } from "../src/pianoroll/pianoRollMath";

const range = (min?: number, max?: number): string[] | null => {
  const pitches = pitchesBetween(min, max);
  return pitches === null ? null : [noteName(pitches.low), noteName(pitches.high)];
};

describe("T-162 AC1 notes as frequencies", () => {
  it.each([
    ["A4", 69, 440],
    ["C3", 48, 130.81],
    ["C4", 60, 261.63],
    ["C-1", 0, 8.18],
    ["G9", 127, 12543.85],
  ])("%s is note %i at %f Hz", (name, pitch, hz) => {
    expect(noteName(pitch)).toBe(name);
    expect(frequencyOfPitch(pitch)).toBe(hz);
    expect(nearestPitch(hz)).toBe(pitch);
  });

  it("finds the nearest note of any frequency, and none for 0 Hz or an unknown value", () => {
    expect(nearestPitch(1000)).toBe(83); // B5, 987.77 Hz
    expect(nearestPitch(17000)).toBe(132); // C10
    expect(nearestPitch(0)).toBeNull();
    expect(nearestPitch(null)).toBeNull();
  });

  it("offers only the notes within the range, and the audible ones if the range is unknown", () => {
    expect(range(20, 20000)).toEqual(["E0", "D#10"]);
    expect(range()).toEqual(["E0", "D#10"]);
    expect(range(440, 880)).toEqual(["A4", "A5"]);
    expect(range(440.01, 879.99)).toEqual(["A#4", "G#5"]);
    expect(range(0, 100)).toEqual(["C-1", "G2"]);
    expect(range(442, 460)).toBeNull();
  });
});

describe("T-162 the shown value of a parameter in Hz", () => {
  it("reads plain values, and texts that mix Hz and kHz", () => {
    const mixed = { unit: "Hz" };
    expect(
      frequencyInHz({ value: 440, text: "440.0 Hz" }, { unit: "Hz", minValue: 20, maxValue: 20000 }),
    ).toEqual({ hz: 440, min: 20, max: 20000 });
    expect(frequencyInHz({ value: undefined, text: "1.20 kHz" }, mixed).hz).toBeCloseTo(1200, 9);
    expect(frequencyInHz({ value: undefined, text: "440 Hz" }, mixed)).toEqual({
      hz: 440,
      min: undefined,
      max: undefined,
    });
    expect(frequencyInHz({ value: undefined, text: "440" }, mixed).hz).toBe(440);
    expect(frequencyInHz({ value: undefined, text: "Off" }, mixed).hz).toBeNull();
    expect(frequencyInHz({ value: undefined, text: "52.0 %" }, mixed).hz).toBeNull();
  });

  it("converts a plain value and its range in kHz, with the unit in the label or only in the text", () => {
    const limits = { minValue: 0.02, maxValue: 20 };
    for (const [text, unit] of [
      ["1.50", "kHz"],
      ["1.50 kHz", ""],
    ] as const) {
      expect(frequencyInHz({ value: 1.5, text }, { unit, ...limits })).toEqual({
        hz: 1500,
        min: 20,
        max: 20000,
      });
    }
  });
});
