// T-164: the drawn compressor curve against the engine (tests/unit/PanelCurveTests.cpp measures it and compares it with
// the same table), the scale of the gain reduction, and its scrolling graph.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import type { LiveDataParams } from "@vibe-daw/schema";
import {
  type CompressorSettings,
  compressorOutputDb,
  ratioDragScale,
} from "../src/panels/compressor/compressorCurve";
import { reductionAxisFor } from "../src/panels/compressor/CompressorPanel";
import { InputDotDrawing, ReductionDrawing } from "../src/panels/compressor/liveLevels";
import type { GraphArea } from "../src/panels/Graph";
import { decibelAxis, linearAxis } from "../src/panels/graphAxis";

interface Table {
  inputDb: number[];
  cases: { parameters: CompressorSettings; outputDb: number[] }[];
}

const table = JSON.parse(
  readFileSync(resolve(import.meta.dirname, "../../tests/fixtures/compressor-curve.json"), "utf8"),
) as Table;

describe("T-164 the drawn compressor curve", () => {
  it("is the engine's measured output, with its hard knee and make-up gain", () => {
    expect(table.cases.length).toBeGreaterThanOrEqual(5);
    const wrong = table.cases.flatMap(({ parameters, outputDb }) =>
      table.inputDb.flatMap((input, index) => {
        const drawn = compressorOutputDb(parameters, input);
        const engine = outputDb[index] ?? NaN;
        return Math.abs(drawn - engine) < 0.1 ? [] : [{ parameters, input, drawn, engine }];
      }),
    );
    expect(wrong).toEqual([]);
  });

  it("drags the ratio by the same way for every doubling, down for more", () => {
    const { toPosition, toValue } = ratioDragScale(20);
    expect([toPosition(1), toPosition(20)]).toEqual([1, 0]);
    expect(toPosition(2) - toPosition(4)).toBeCloseTo(toPosition(8) - toPosition(16), 9);
    for (const ratio of [1, 1.5, 4, 20]) expect(toValue(toPosition(ratio))).toBeCloseTo(ratio, 9);
  });

  it("has a gain reduction scale that holds a sound at full scale, without the make-up gain", () => {
    const range = (threshold: number, ratio: number, makeup = 0) =>
      -reductionAxisFor({ threshold, ratio, makeup }).min;
    expect([range(0, 20), range(-20, 4), range(-20, 4, 24), range(-40, 4), range(-60, 20)]).toEqual([
      12, 24, 24, 36, 60,
    ]);
  });
});

/** A canvas that remembers the line of the graph (px) and the number. */
function recorder() {
  const drawn = { line: [] as [number, number][], text: "" };
  let path: [number, number][] = [];
  const add = (x: number, y: number): void => void path.push([x, y]);
  const context = {
    canvas: {},
    beginPath: () => (path = []),
    moveTo: add,
    lineTo: add,
    fill: () => undefined,
    stroke: () => (drawn.line = path),
    fillText: (text: string) => (drawn.text = text),
  } as unknown as CanvasRenderingContext2D;
  return { drawn, context };
}

describe("T-164 AC3 the graph of the gain reduction", () => {
  beforeEach(() => vi.stubGlobal("getComputedStyle", () => ({ getPropertyValue: () => "" })));
  afterEach(() => vi.unstubAllGlobals());

  // 100 px per second and 10 px per dB, so positions read as values.
  const graph = {
    x: linearAxis(-6, 0),
    y: decibelAxis(-24, 0, 6),
    width: 600,
    height: 240,
  } as unknown as GraphArea;
  const message = (gainReductionDb: number): LiveDataParams => ({
    deviceId: "1",
    output: { peakDb: 0, spectrum: [] },
    gainReductionDb,
  });

  it("scrolls the values to the left, holds the last one and is flat after the sound has left it", () => {
    const { drawn, context } = recorder();
    const drawing = new ReductionDrawing();
    expect(drawing.draw(context, graph, 900)).toBe(false);
    expect(drawn).toEqual({ line: [], text: "GR  0.0 dB" });
    drawing.receive(message(6), [], 1000);
    drawing.receive(message(12), [], 1033);
    drawing.receive(message(0), [], 1066);
    expect(drawing.draw(context, graph, 2066)).toBe(true);
    expect(drawn.text).toBe("GR  \u221212.0 dB");
    const at = (x: number) => drawn.line.find(([px]) => Math.abs(px - x) < 0.5)?.[1];
    expect(at(500 - 6.6)).toBeCloseTo(60);
    expect(at(500 - 3.3)).toBeCloseTo(120);
    expect(at(500)).toBeCloseTo(0);
    expect(drawn.line[drawn.line.length - 1]).toEqual([600, 0]);
    expect(drawing.draw(context, graph, 7000)).toBe(true);
    expect(drawing.draw(context, graph, 7200)).toBe(false); // nothing left to move
    expect(drawn.text).toBe("GR  0.0 dB");
  });

  it("does not draw a slope over a pause without messages", () => {
    const { drawn, context } = recorder();
    const drawing = new ReductionDrawing();
    drawing.receive(message(0), [], 1000);
    drawing.receive(message(6), [], 4000);
    drawing.draw(context, graph, 4000);
    const early = drawn.line.filter(([x]) => x < 590);
    expect(early.every(([, y]) => y === 0)).toBe(true);
    expect(drawn.line[drawn.line.length - 1]).toEqual([600, 60]);
  });

  it("does not show an old number after more than 6 s off screen", () => {
    const { drawn, context } = recorder();
    const drawing = new ReductionDrawing();
    drawing.receive(message(18), [], 1000);
    drawing.receive(null, [], 1100); // off screen before anything was drawn
    expect(drawing.draw(context, graph, 18000)).toBe(false);
    expect(drawn).toEqual({ line: [], text: "GR  0.0 dB" });
  });

  it("returns to zero when the data stops, and keeps a value below the graph at its edge", () => {
    const { drawn, context } = recorder();
    const drawing = new ReductionDrawing();
    drawing.receive(message(40), [], 1000);
    drawing.draw(context, graph, 1000);
    expect(drawn.line[drawn.line.length - 1]).toEqual([600, 240]);
    expect(drawn.text).toBe("GR  \u221240.0 dB"); // the number tells the truth
    drawing.receive(null, [], 1100);
    drawing.draw(context, graph, 1400);
    expect(drawn.line[drawn.line.length - 1]).toEqual([600, 0]);
  });
});

describe("T-164 the dot of the input level", () => {
  beforeEach(() => vi.stubGlobal("getComputedStyle", () => ({ getPropertyValue: () => "" })));
  afterEach(() => vi.unstubAllGlobals());

  it("stands on the curve, and on output = input while the device is bypassed", () => {
    const drawn: [number, number][] = [];
    const context = {
      canvas: {},
      beginPath: () => undefined,
      arc: (x: number, y: number) => drawn.push([x, y]),
      fill: () => undefined,
      stroke: () => undefined,
    } as unknown as CanvasRenderingContext2D;
    // 10 px per dB.
    const axis = linearAxis(-60, 0);
    const graph = { x: axis, y: axis, width: 600, height: 600 } as unknown as GraphArea;
    const dot = new InputDotDrawing();
    dot.receive({ deviceId: "1", input: { peakDb: -6, spectrum: [] }, output: { peakDb: 0, spectrum: [] } });
    dot.follow({ threshold: -30, ratio: 4, makeup: 0 });
    dot.draw(context, graph, 0);
    dot.follow(null);
    dot.draw(context, graph, 16);
    expect(drawn.map((at) => at.map(Math.round))).toEqual([
      [540, 240],
      [540, 60],
    ]);
  });
});
