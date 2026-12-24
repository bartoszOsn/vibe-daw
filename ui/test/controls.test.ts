// T-161: the rules shared by all sliders and knobs that need no browser: typed numbers, the fine drag, and what
// is said about a refused text.
import { describe, expect, it } from "vitest";
import { DragPosition } from "../src/controls/dragPosition";
import { normalizeNumberText } from "../src/controls/numberText";
import { refusedText } from "../src/devices/parameterModel";
import { RpcError } from "../src/engine/rpcClient";
import { formatPan, parsePan, parseVolumeDb } from "../src/mixer/mixerScale";

describe("T-161 AC2 typed numbers", () => {
  it.each([
    ["1,2 kHz", "1.2 kHz"],
    [" -6,5 dB ", "-6.5 dB"],
    [",5", ".5"],
    ["1.2 kHz", "1.2 kHz"],
    ["\u22126 dB", "-6 dB"],
    ["12,5L", "12.5L"],
  ])("reads %j as %j", (typed, expected) => {
    expect(normalizeNumberText(typed)).toBe(expected);
  });

  it.each(["1,200.5 Hz", "1,2,3", "High, wide", "Low-pass", ""])("leaves %j to the engine", (typed) => {
    expect(normalizeNumberText(typed)).toBe(typed);
  });
});

describe("T-161 AC3 typed mixer values", () => {
  it.each([
    ["-6.5", -6.5],
    ["-6,5 dB", -6.5],
    ["+3db", 3],
    ["-inf", -100],
    ["-inf dB", -100],
    ["-\u221e", -100],
    ["6", 6],
    ["6.1", null],
    ["-101", null],
    ["loud", null],
    ["-6 Hz", null],
    ["", null],
  ])("volume %j is %j", (typed, expected) => {
    expect(parseVolumeDb(typed)).toBe(expected);
  });

  it.each([
    ["25L", -0.5],
    ["l25", -0.5],
    ["10 R", 0.2],
    ["12,5R", 0.25],
    ["L 12,5", -0.25],
    ["C", 0],
    ["centre", 0],
    ["0", 0],
    ["-25", -0.5],
    ["50R", 1],
    ["51R", null],
    ["-10L", null],
    ["left", null],
    ["", null],
  ])("pan %j is %j", (typed, expected) => {
    expect(parsePan(typed)).toBe(expected);
  });

  it("reads back every pan it shows", () => {
    for (let units = -50; units <= 50; units++)
      expect(parsePan(formatPan(units / 50))).toBeCloseTo(units / 50, 9);
  });
});

describe("T-161 AC2 Shift-drag", () => {
  it("is ten times finer", () => {
    expect(new DragPosition(0.5, false).move(0.2, false)).toBeCloseTo(0.7, 9);
    expect(new DragPosition(0.5, true).move(0.2, true)).toBeCloseTo(0.52, 9);
  });

  it("does not jump when Shift is pressed or released during the drag", () => {
    const drag = new DragPosition(0.2, false);
    expect(drag.move(0.4, false)).toBeCloseTo(0.6, 9);
    expect(drag.move(0.4, true)).toBeCloseTo(0.6, 9); // pressed: same place
    expect(drag.move(0.5, true)).toBeCloseTo(0.61, 9);
    expect(drag.move(0.5, false)).toBeCloseTo(0.61, 9); // released: same place
    expect(drag.move(0.6, false)).toBeCloseTo(0.71, 9);
  });

  it("is fine from the end of the range when Shift is pressed beyond it", () => {
    const drag = new DragPosition(0.9, false);
    expect(drag.move(0.8, false)).toBe(1);
    expect(drag.move(0.7, true)).toBeCloseTo(0.99, 9);
  });
});

describe("T-163 the start position of a drag", () => {
  it("is recognized when the pointer comes back, also after Shift was pressed and released on the way", () => {
    const start = Math.log(1234.56 / 20) / Math.log(1000);
    const drag = new DragPosition(start, false);
    expect(drag.isStart(drag.move(0, false))).toBe(true);
    expect(drag.isStart(drag.move(0.001, false))).toBe(false);
    for (const [travel, fine] of [
      [0.1, false],
      [0.1, true],
      [0.1, false],
    ] as const) {
      expect(drag.isStart(drag.move(travel, fine))).toBe(false);
    }
    expect(drag.isStart(drag.move(0, false))).toBe(true);
  });

  it("also counts for a value outside the control's range", () => {
    const drag = new DragPosition(1.2, false);
    expect(drag.isStart(drag.move(0, false))).toBe(true);
    expect(drag.isStart(drag.move(-0.4, false))).toBe(false);
  });
});

describe("T-161 AC2 refused text", () => {
  const cutoff = { name: "Cutoff", text: "1.00 kHz", unit: "Hz" };
  const invalid = new RpcError(-32602, "params.text: technical", { code: "invalid_params" });

  it("names the range, or the shown text if the range is not known", () => {
    expect(refusedText({ ...cutoff, minValue: 20, maxValue: 20000 }, " x ", invalid)).toBe(
      "Cutoff cannot be set to \u201cx\u201d. Type a number from 20 to 20000 Hz.",
    );
    expect(refusedText(cutoff, "x", invalid)).toContain("for example 1.00 kHz.");
  });

  it("passes other failures on", () => {
    expect(refusedText(cutoff, "x", new Error("Not connected"))).toBe("Could not set Cutoff: Not connected");
  });
});
