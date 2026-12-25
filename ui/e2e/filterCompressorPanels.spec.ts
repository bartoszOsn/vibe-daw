// T-164: the panels of the filter and the compressor. AC1 dragging the filter point, the threshold and the ratio; AC2 the
// drawn filter curve against a render of the engine; AC3 the gain reduction during a sound and after it. Every result is
// checked in the engine. The curves at other rates and limits: test/filterResponse.test.ts, test/compressorCurve.test.ts.
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { compressorOutputDb } from "../src/panels/compressor/compressorCurve";
import { controllableConnection, expect, openUi, test } from "./fixtures";
import {
  drawnValues,
  expectOneStep,
  levelIn,
  mark,
  newestStep,
  picture,
  RATE,
  set,
  toneFile,
  watchTraffic,
} from "./panelHelpers";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-164");

async function screenshot(target: Page | Locator, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await target.screenshot({ path: resolve(reportDir, name) });
}

let folder = "";
test.beforeAll(() => {
  folder = mkdtempSync(join(tmpdir(), "vibe-panels-"));
});
test.afterAll(() => rmSync(folder, { recursive: true, force: true }));

/** A device's panel in the page and its values in the engine. */
function panelOf(page: Page, agent: EngineClient, deviceId: string, name: string) {
  const device = page.getByTestId(`device-${deviceId}`);
  const point = (pointName: string): Locator =>
    device.getByRole("slider", { name: `${name} ${pointName}`, exact: true });
  const value = async (parameterId: string): Promise<number> => {
    const { parameter } = await agent.call("device.getParameter", { deviceId, parameterId });
    if (parameter.value === undefined) throw new Error(`${parameterId} has no plain value`);
    return parameter.value;
  };
  const centre = async (pointName: string): Promise<{ x: number; y: number }> => {
    const box = await point(pointName).boundingBox();
    if (box === null) throw new Error(`${pointName} is not visible`);
    return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  };
  return { deviceId, device, point, value, centre };
}

/** An audio track with one effect, selected in the UI. */
async function openPanel(page: Page, agent: EngineClient, pluginId: "filter" | "compressor") {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bass" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const panel = panelOf(page, agent, device.id, device.name);
  await expect(panel.device.getByRole("group", { name: `${device.name} curve` })).toBeVisible();
  return { trackId: track.id, ...panel };
}

/** Presses at `from`, moves by (dx, dy) and keeps the button down. */
async function dragBy(page: Page, from: { x: number; y: number }, dx: number, dy: number): Promise<void> {
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(from.x + dx, from.y + dy, { steps: 8 });
}

test("T-164 AC1 dragging the filter point changes cutoff and resonance live, as one undo step", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, device, point, value, centre } = await openPanel(page, agent, "filter");
  const read = async () => [await value("cutoff"), await value("resonance")];
  const start = await read();
  let before = await mark(agent, trackId);
  const curve = device.getByTestId(`filter-curve-${deviceId}`);
  const first = await curve.getAttribute("d");
  const at = await centre("Point");

  await dragBy(page, at, -70, -30);
  await expect.poll(() => value("cutoff")).toBeLessThan(500);
  await expect.poll(() => value("resonance")).toBeGreaterThan(2);
  expect(await curve.getAttribute("d")).not.toBe(first);
  await expect(device.locator(".graph-point-numbers:visible")).toHaveText(/^[\d.]+ Hz {2}Q [\d.]+$/);
  await expect.poll(async () => Math.abs((await centre("Point")).x - (at.x - 70))).toBeLessThan(1);
  await expect.poll(async () => Math.abs((await centre("Point")).y - (at.y - 30))).toBeLessThan(1);
  expect(await newestStep(agent)).toBe(before);
  await screenshot(page, "filter-drag.png");
  await page.mouse.up();
  await expectOneStep(agent, before);
  await agent.call("edit.undo", {});
  expect(await read()).toEqual(start);
  await expect.poll(async () => (await centre("Point")).x).toBeCloseTo(at.x, 0);

  // Past every edge the values stop at their limits.
  await dragBy(page, at, 900, -400);
  await page.mouse.up();
  await expect.poll(read).toEqual([20000, 10]);
  await dragBy(page, await centre("Point"), -1100, 500);
  await page.mouse.up();
  await expect.poll(read).toEqual([20, 0.5]);

  // The wheel turns the resonance; a double-click restores both values.
  await set(agent, deviceId, { cutoff: 440, resonance: 2 });
  await expect(point("Point")).toHaveAttribute("aria-valuenow", "440");
  before = await mark(agent, trackId);
  await point("Point").hover();
  await page.mouse.wheel(0, -100);
  await expectOneStep(agent, before);
  expect(await value("resonance")).toBeGreaterThan(2);
  expect(await value("cutoff")).toBe(440);
  before = await mark(agent, trackId);
  await point("Point").dblclick();
  await expect.poll(read).toEqual(start);
  await expectOneStep(agent, before);
});

const TONES = [30, 100, 300, 600, 900, 1100, 1500, 2500, 5000, 9000, 14000, 19000];

test("T-164 AC2 the drawn filter curve is the response of a render within 0.5 dB, in both modes", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, device } = await openPanel(page, agent, "filter");
  await agent.call("clip.importAudio", { trackId, filePath: toneFile(folder, 3, TONES, 0.05), start: 0 });
  const render = async (name: string): Promise<string> => {
    const path = join(folder, name);
    await agent.call("project.render", { path, start: 0, end: 6, sampleRate: RATE });
    return path;
  };
  await agent.call("device.setBypass", { deviceId, bypassed: true });
  const dry = await render("dry.wav");
  await agent.call("device.setBypass", { deviceId, bypassed: false });
  await set(agent, deviceId, { cutoff: 1000, resonance: 4 });
  const mode = device.getByRole("combobox", { name: "Filter Mode" });
  const curve = device.getByTestId(`filter-curve-${deviceId}`);
  await expect(device.getByRole("slider", { name: "Filter Point" })).toHaveAttribute(
    "aria-valuetext",
    /1000.*Q 4\.000/,
  );
  for (const [index, name] of ["Low-pass", "High-pass"].entries()) {
    const previous = await curve.getAttribute("d");
    if (index > 0) {
      await mode.selectOption({ label: name });
      await expect.poll(() => curve.getAttribute("d")).not.toBe(previous);
    }
    const wet = await render(`${name}.wav`);
    // Only what lies on the graph can be read from it.
    const inside = TONES.map((hz) => ({ hz, engine: levelIn(wet, hz) - levelIn(dry, hz) })).filter(
      ({ engine }) => engine > -32,
    );
    expect(inside.length).toBeGreaterThanOrEqual(8);
    const drawn = await drawnValues(
      curve,
      inside.map(({ hz }) => Math.log(hz / 20) / Math.log(1000)),
      [-32, 24],
    );
    inside.forEach(({ hz, engine }, i) => {
      expect(
        Math.abs((drawn[i] ?? NaN) - engine),
        `${name}, ${String(hz)} Hz: engine ${String(engine)}`,
      ).toBeLessThan(0.5);
    });
  }
});

test("T-164 the filter shows the live spectrum behind its curve", async ({ page, agent }) => {
  const { trackId, deviceId, device } = await openPanel(page, agent, "filter");
  const canvas = device.getByTestId(`spectrum-${deviceId}`);
  expect((await picture(canvas)).painted).toBe(0);
  await set(agent, deviceId, { cutoff: 900, resonance: 3 });
  const filePath = toneFile(folder, 4, [55, 110, 221, 440, 1003, 2100, 4300, 8000], 0.08);
  await agent.call("clip.importAudio", { trackId, filePath, start: 0 });
  await agent.call("transport.play", {});
  await expect.poll(async () => (await picture(canvas)).painted).toBeGreaterThan(500);
  await page.waitForTimeout(500);
  await screenshot(page, "filter-playing.png");
  await agent.call("transport.stop", {});
  await expect.poll(async () => (await picture(canvas)).painted, { timeout: 10_000 }).toBe(0);
});

test("T-164 AC1 dragging the threshold and the ratio changes them live, one undo step each", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, device, point, value, centre } = await openPanel(page, agent, "compressor");
  const start = [await value("threshold"), await value("ratio")];
  const curve = device.getByTestId(`compressor-curve-${deviceId}`);

  // The threshold follows the pointer sideways; the ratio stays.
  let before = await mark(agent, trackId);
  let first = await curve.getAttribute("d");
  let at = await centre("Threshold point");
  await dragBy(page, at, -50, -4);
  await expect.poll(() => value("threshold")).toBeLessThan(-30);
  expect(await curve.getAttribute("d")).not.toBe(first);
  await expect.poll(async () => Math.abs((await centre("Threshold point")).x - (at.x - 50))).toBeLessThan(1);
  expect(await newestStep(agent)).toBe(before);
  await screenshot(page, "compressor-threshold-drag.png");
  await page.mouse.up();
  await expectOneStep(agent, before);
  expect(await value("ratio")).toBe(start[1]);
  await agent.call("edit.undo", {});
  expect(await value("threshold")).toBe(start[0]);
  await expect.poll(async () => (await centre("Threshold point")).x).toBeCloseTo(at.x, 0);

  // The ratio: down for more. The whole height of the graph is the whole range; the point stays on the curve.
  const plot = await device.locator(".graph-plot").first().boundingBox();
  if (plot === null) throw new Error("no graph");
  const ratioAfter = (from: number, down: number): number => from * 20 ** (down / plot.height);
  before = await mark(agent, trackId);
  first = await curve.getAttribute("d");
  at = await centre("Ratio point");
  await dragBy(page, at, 3, -30);
  await expect.poll(() => value("ratio")).toBeCloseTo(ratioAfter(start[1] ?? NaN, -30), 1);
  expect(await curve.getAttribute("d")).not.toBe(first);
  const end = compressorOutputDb({ threshold: start[0] ?? NaN, ratio: await value("ratio"), makeup: 0 }, 6);
  const endY = plot.y + ((6 - end) / 66) * plot.height;
  await expect.poll(async () => Math.abs((await centre("Ratio point")).y - endY)).toBeLessThan(1);
  expect(await newestStep(agent)).toBe(before);
  await page.mouse.up();
  await expectOneStep(agent, before);
  expect(await value("threshold")).toBe(start[0]);
  await dragBy(page, await centre("Ratio point"), 0, 300);
  await page.mouse.up();
  await expect.poll(() => value("ratio")).toBe(20);
  await dragBy(page, await centre("Ratio point"), 0, -300);
  await page.mouse.up();
  await expect.poll(() => value("ratio")).toBe(1);

  // The same travel at every threshold (review: 3 px went from 4 to 20 at 0 dB).
  for (const threshold of [0, -20, -60]) {
    await set(agent, deviceId, { threshold, ratio: 4 });
    await expect(point("Threshold point")).toHaveAttribute("aria-valuenow", String(threshold));
    await expect(point("Ratio point")).toHaveAttribute("aria-valuenow", "4");
    await dragBy(page, await centre("Ratio point"), 0, 10);
    await page.mouse.up();
    await expect.poll(() => value("ratio")).toBeCloseTo(ratioAfter(4, 10), 1);
  }

  // Both work with the make-up gain, which lifts the points with the curve, and at a threshold of 0 dB.
  await set(agent, deviceId, { threshold: 0, ratio: 4, makeup: 24 });
  await expect(point("Ratio point")).toHaveAttribute("aria-valuenow", "4");
  await expect
    .poll(async () => (await centre("Threshold point")).y)
    .toBeLessThan((await centre("Ratio point")).y + 20);
  await dragBy(page, await centre("Threshold point"), -40, 0);
  await page.mouse.up();
  await expect.poll(() => value("threshold")).toBeLessThan(-8);
  await dragBy(page, await centre("Ratio point"), 0, 20);
  await expect.poll(() => value("ratio")).toBeGreaterThan(5);
  await screenshot(device, "compressor-ratio-drag-makeup.png");
  await page.mouse.up();

  // Each point has one value, so the keyboard and the wheel treat it as a slider: up and right are more.
  await set(agent, deviceId, { threshold: -30, ratio: 4, makeup: 0 });
  await expect(point("Threshold point")).toHaveAttribute("aria-valuenow", "-30");
  await expect(point("Ratio point")).toHaveAttribute("aria-valuenow", "4");
  await point("Threshold point").focus();
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => value("threshold")).toBe(-29.5);
  await page.keyboard.press("ArrowUp");
  await expect.poll(() => value("threshold")).toBe(-29);
  await page.keyboard.press("PageDown");
  await expect.poll(() => value("threshold")).toBe(-33);
  await set(agent, deviceId, { threshold: -29.5 });
  await expect(point("Threshold point")).toHaveAttribute("aria-valuenow", "-29.5");
  await expect(point("Threshold point")).toHaveAttribute("aria-orientation", "horizontal");
  await expect(point("Ratio point")).toHaveAttribute("aria-orientation", "vertical");
  await expect(point("Ratio point")).toHaveAttribute("aria-valuetext", "4.00 to 1");
  const number = device.getByRole("slider", { name: "Compressor Ratio", exact: true });
  for (const [more, less] of [
    ["ArrowUp", "ArrowDown"],
    ["ArrowRight", "ArrowLeft"],
    ["PageUp", "PageDown"],
  ] as const) {
    for (const control of [point("Ratio point"), number]) {
      await set(agent, deviceId, { ratio: 4 });
      await expect(point("Ratio point")).toHaveAttribute("aria-valuenow", "4");
      await control.focus();
      await page.keyboard.press(more);
      await expect.poll(() => value("ratio")).toBeGreaterThan(4);
      const raised = await value("ratio");
      await expect(point("Ratio point")).toHaveAttribute("aria-valuenow", String(raised));
      await page.keyboard.press(less);
      await expect.poll(() => value("ratio")).toBeCloseTo(4, 1);
    }
  }
  await point("Ratio point").focus();
  await page.keyboard.press("End");
  await expect.poll(() => value("ratio")).toBe(20);
  await page.keyboard.press("Home");
  await expect.poll(() => value("ratio")).toBe(1);
  before = await mark(agent, trackId);
  await point("Ratio point").hover();
  await page.mouse.wheel(0, -100);
  await expectOneStep(agent, before);
  expect(await value("ratio")).toBeGreaterThan(1);
  before = await mark(agent, trackId);
  await point("Threshold point").hover();
  await page.mouse.wheel(0, -100);
  await expectOneStep(agent, before);
  expect(await value("threshold")).toBe(-29);
  await point("Ratio point").focus();
  await page.keyboard.press("Delete");
  await expect.poll(() => value("ratio")).toBe(start[1]);
  expect(await value("threshold")).toBe(-29);
});

/** The gain reduction (dB) at the right end of the scrolling graph, i.e. now. */
const shownReduction = (canvas: Locator, range: number): Promise<number> =>
  canvas.evaluate((element: HTMLCanvasElement, range) => {
    const { width, height } = element;
    const column = element.getContext("2d")?.getImageData(width - 2, 0, 1, height).data ?? [];
    let lowest = -1;
    for (let y = 0; y < height; y += 1) if ((column[4 * y + 3] ?? 0) > 60) lowest = y;
    return lowest < 0 ? 0 : (lowest / height) * range;
  }, range);

/** Whether any reduction is on the graph; the number in the lower left corner does not count. */
const reductionDrawn = (canvas: Locator): Promise<boolean> =>
  canvas.evaluate((element: HTMLCanvasElement) => {
    const { width, height } = element;
    const top = element.getContext("2d")?.getImageData(0, 0, width, Math.floor(height / 2)).data ?? [];
    for (let i = 3; i < top.length; i += 4) if ((top[i] ?? 0) > 0) return true;
    return false;
  });

/** Centre of the dot in fractions of the plot (y up), or null. */
const dotAt = (canvas: Locator): Promise<{ x: number; y: number } | null> =>
  canvas.evaluate((element: HTMLCanvasElement) => {
    const { width, height } = element;
    const data = element.getContext("2d")?.getImageData(0, 0, width, height).data ?? [];
    let [left, right, top, bottom] = [Infinity, -1, Infinity, -1];
    for (let i = 0; i < width * height; i += 1) {
      if ((data[4 * i + 3] ?? 0) < 128) continue;
      const [x, y] = [i % width, Math.floor(i / width)];
      left = Math.min(left, x);
      right = Math.max(right, x);
      top = Math.min(top, y);
      bottom = Math.max(bottom, y);
    }
    return right < 0 ? null : { x: (left + right + 1) / 2 / width, y: 1 - (top + bottom + 1) / 2 / height };
  });

/** One loud sine, 0.5 = -6 dBFS, for `seconds`. */
const loudTone = async (agent: EngineClient, trackId: string, seconds: number): Promise<void> => {
  const filePath = toneFile(folder, seconds, [1000], 0.5);
  await agent.call("clip.importAudio", { trackId, filePath, start: 0 });
};

// Threshold -30 dB, ratio 4, input -6 dB: 18 dB less, on a scale of 24 dB.
const SETTINGS = { threshold: -30, ratio: 4 };
const REDUCTION = 18;
const RANGE = 24;

test("T-164 AC3 gain reduction shows while a loud signal plays and returns to zero after it", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, device } = await openPanel(page, agent, "compressor");
  await set(agent, deviceId, SETTINGS);
  await loudTone(agent, trackId, 4);
  const graph = device.getByTestId(`gain-reduction-${deviceId}`);
  const dot = device.getByTestId(`input-dot-${deviceId}`);
  expect(await reductionDrawn(graph)).toBe(false);
  expect(await dotAt(dot)).toBeNull();

  await agent.call("transport.play", {});
  await expect.poll(async () => Math.abs((await shownReduction(graph, RANGE)) - REDUCTION)).toBeLessThan(1.5);
  const { gainReductionDb } = await agent.call("live.getData", { deviceId });
  expect(Math.abs((gainReductionDb ?? NaN) - (await shownReduction(graph, RANGE)))).toBeLessThan(1);
  // The dot: input -6 dB, on the curve at -30 + 24 / 4 = -24 dB.
  const shown = await dotAt(dot);
  expect(Math.abs((shown?.x ?? NaN) * 66 - 60 - -6)).toBeLessThan(1);
  expect(Math.abs((shown?.y ?? NaN) * 66 - 60 - -24)).toBeLessThan(1);
  await page.waitForTimeout(1000); // more of the graph on the picture
  await screenshot(page, "compressor-playing.png");

  // The transport goes on after the sound: its end scrolls by, and nothing stays.
  await expect.poll(() => shownReduction(graph, RANGE), { timeout: 10_000 }).toBe(0);
  expect(await reductionDrawn(graph)).toBe(true);
  await screenshot(device, "compressor-after-sound.png");
  await expect.poll(() => dotAt(dot), { timeout: 10_000 }).toBeNull();
  await expect.poll(() => reductionDrawn(graph), { timeout: 15_000 }).toBe(false);
  await agent.call("transport.stop", {});
});

test("T-164 AC3 gain reduction returns to zero on stop, on bypass, in a hidden panel and offline", async ({
  page,
  agent,
}) => {
  test.setTimeout(60_000);
  const connection = await controllableConnection(page);
  const traffic = watchTraffic(page);
  const { trackId, deviceId, device } = await openPanel(page, agent, "compressor");
  await set(agent, deviceId, SETTINGS);
  await loudTone(agent, trackId, 4);
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 8 });
  const graph = device.getByTestId(`gain-reduction-${deviceId}`);
  const now = () => shownReduction(graph, RANGE);
  const expectReduction = () => expect.poll(now, { timeout: 10_000 }).toBeGreaterThan(REDUCTION - 2);
  const expectNone = () => expect.poll(now, { timeout: 10_000 }).toBe(0);

  await agent.call("transport.play", {});
  await expectReduction();
  await agent.call("transport.stop", {});
  await expectNone();

  await agent.call("transport.play", {});
  await expectReduction();
  await agent.call("device.setBypass", { deviceId, bypassed: true });
  await expectNone();
  // The sound passes unchanged now: the dot stands on the line output = input, not on the grey curve.
  const dot = device.getByTestId(`input-dot-${deviceId}`);
  await expect
    .poll(async () => {
      const at = await dotAt(dot);
      return Math.max(Math.abs((at?.x ?? NaN) * 66 - 54), Math.abs((at?.y ?? NaN) * 66 - 54));
    })
    .toBeLessThan(1);
  await page.waitForTimeout(300); // the number follows every quarter second
  await screenshot(device, "compressor-bypassed.png");
  await agent.call("device.setBypass", { deviceId, bypassed: false });
  await expectReduction();

  // Hidden while it plays, stopped meanwhile: the graph is at zero when it comes back. One watch serves both layers.
  const hide = (hidden: boolean) =>
    page.evaluate((value) => {
      Object.defineProperty(document, "hidden", { configurable: true, get: () => value });
      document.dispatchEvent(new Event("visibilitychange"));
    }, hidden);
  expect(traffic.sent).toEqual(["live.watch"]);
  await hide(true);
  await expect.poll(() => traffic.watched.size).toBe(0);
  await agent.call("transport.stop", {});
  await page.waitForTimeout(1000);
  await hide(false);
  await expect.poll(() => traffic.watched.size).toBe(1);
  await expectNone();
  await page.waitForTimeout(300);
  expect(await now()).toBe(0);

  // The same when it plays on: hidden for a while, then live again.
  await agent.call("transport.play", {});
  await expectReduction();
  await hide(true);
  await page.waitForTimeout(500);
  await hide(false);
  await expectReduction();

  connection.setOffline(true);
  await expectNone();
  connection.setOffline(false);
  await expectReduction();
  await agent.call("transport.stop", {});
  await expectNone();
});

test("T-164 several open panels draw live without React", async ({ page, agent }) => {
  const { trackId, deviceId, device } = await openPanel(page, agent, "compressor");
  await page.setViewportSize({ width: 2560, height: 900 });
  await set(agent, deviceId, SETTINGS);
  const canvases = [
    device.getByTestId(`gain-reduction-${deviceId}`),
    device.getByTestId(`input-dot-${deviceId}`),
  ];
  for (const pluginId of ["filter", "compressor", "eq"]) {
    const { device: added } = await agent.call("device.addEffect", { trackId, pluginId });
    if (pluginId === "compressor") {
      await set(agent, added.id, { threshold: -50 }); // below what the first one leaves
      canvases.push(page.getByTestId(`gain-reduction-${added.id}`));
    } else canvases.push(page.getByTestId(`spectrum-${added.id}`));
  }
  // The level goes up and down by 24 dB all the time, so that every graph moves whenever one looks: 8 s at 120 bpm.
  const swell = (time: number): number => 10 ** ((-24 * Math.abs(((time / 2) % 2) - 1)) / 20);
  const filePath = toneFile(folder, 8, [110, 440, 1760], 0.2, swell);
  await agent.call("clip.importAudio", { trackId, filePath, start: 0 });
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 16 });
  await agent.call("transport.play", {});
  for (const canvas of canvases) {
    await expect.poll(async () => (await picture(canvas)).painted).toBeGreaterThan(20);
  }
  await page.waitForTimeout(2500);
  await screenshot(page, "panels-playing.png");

  const list = device.locator("..");
  await list.evaluate((element) => {
    const seen = { changes: 0, frames: 0 };
    new MutationObserver((records) => {
      seen.changes += records.length;
    }).observe(element, { subtree: true, childList: true, attributes: true, characterData: true });
    const count = (): void => {
      seen.frames += 1;
      requestAnimationFrame(count);
    };
    requestAnimationFrame(count);
    Object.assign(window, { panelsSeen: seen });
  });
  const pictures = canvases.map(() => new Set<number>());
  const started = Date.now();
  for (let i = 0; i < 15; i += 1) {
    for (const [index, canvas] of canvases.entries()) pictures[index]?.add((await picture(canvas)).sum);
    await page.waitForTimeout(100);
  }
  const seen = await page.evaluate(
    () => (window as unknown as { panelsSeen: { changes: number; frames: number } }).panelsSeen,
  );
  test.info().annotations.push({
    type: "frames per second",
    description: String((1000 * seen.frames) / (Date.now() - started)),
  });
  for (const different of pictures) expect(different.size).toBeGreaterThan(5);
  expect(seen.changes).toBe(0);
  await agent.call("transport.stop", {});
});
