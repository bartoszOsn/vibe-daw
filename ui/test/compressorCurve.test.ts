// T-164: the drawn compressor curve against the engine (tests/unit/PanelCurveTests.cpp measures it and compares it with
// the same table), the scale of the gain reduction, and its scrolling graph.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import type { LiveDataParams } from "@vibe-daw/schema";
import {
  type CompressorSettings,
  compressorOutputDb,
  ratioThrough,
} from "../src/panels/compressor/compressorCurve";
import { reductionAxisFor } from "../src/panels/compressor/CompressorPanel";
import { ReductionDrawing } from "../src/panels/compressor/liveLevels";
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

  it("gives the ratio for a point on it", () => {
    for (const settings of [
      { threshold: -20, ratio: 4, makeup: 0 },
      { threshold: 0, ratio: 20, makeup: 24 },
    ]) {
      expect(ratioThrough(settings, 6, compressorOutputDb(settings, 6))).toBeCloseTo(settings.ratio, 9);
    }
    expect(ratioThrough({ threshold: -20, makeup: 0 }, 6, -25)).toBe(Infinity);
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
