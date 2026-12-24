// T-163: the graphical panel framework with the EQ panel. AC1 the drawn curve against a render of the engine; AC2
// dragging, wheel, keys and defaults of the band points; AC3 the live spectrum and its subscription. Also the panel on
// every kind of channel, and changes by an agent. Every result is checked in the engine.
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { controllableConnection, expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-163");

async function screenshot(target: Page | Locator, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await target.screenshot({ path: resolve(reportDir, name) });
}

const RATE = 48000;
const TONES = [20, 40, 80, 150, 400, 1000, 2500, 5000, 9000, 14000, 19000, 20000];

/** Mono 32-bit float WAV of sine waves with whole periods per second. */
function toneFile(folder: string, seconds: number, tones: readonly number[], amplitude: number): string {
  const frames = seconds * RATE;
  const file = Buffer.alloc(44 + frames * 4);
  file.write("RIFF", 0);
  file.writeUInt32LE(36 + frames * 4, 4);
  file.write("WAVEfmt ", 8);
  file.writeUInt32LE(16, 16);
  file.writeUInt16LE(3, 20); // IEEE float
  file.writeUInt16LE(1, 22);
  file.writeUInt32LE(RATE, 24);
  file.writeUInt32LE(RATE * 4, 28);
  file.writeUInt16LE(4, 32);
  file.writeUInt16LE(32, 34);
  file.write("data", 36);
  file.writeUInt32LE(frames * 4, 40);
  for (let i = 0; i < frames; i += 1) {
    const sum = tones.reduce((total, hz) => total + Math.sin((2 * Math.PI * hz * i) / RATE), 0);
    file.writeFloatLE(sum * amplitude, 44 + i * 4);
  }
  const path = join(folder, `tones-${String(tones.length)}.wav`);
  writeFileSync(path, file);
  return path;
}

/** Level in dB of `hz` in the last second of the left channel of a stereo float WAV. */
function levelIn(path: string, hz: number): number {
  const file = readFileSync(path);
  const data = file.indexOf("data", 12, "latin1");
  const frames = file.readUInt32LE(data + 4) / 8;
  let [re, im] = [0, 0];
  for (let i = frames - RATE; i < frames; i += 1) {
    const sample = file.readFloatLE(data + 8 + i * 8);
    const phase = (2 * Math.PI * hz * i) / RATE;
    re += sample * Math.cos(phase);
    im += sample * Math.sin(phase);
  }
  return 20 * Math.log10(Math.hypot(re, im));
}

let folder = "";
test.beforeAll(() => {
  folder = mkdtempSync(join(tmpdir(), "vibe-eq-"));
});
test.afterAll(() => rmSync(folder, { recursive: true, force: true }));

/** The EQ on a channel as the tests use it. */
async function eqOf(page: Page, agent: EngineClient, deviceId: string) {
  const device = page.getByTestId(`device-${deviceId}`);
  const graph = device.getByRole("group", { name: "EQ curve" });
  await expect(graph).toBeVisible();
  const point = (name: string): Locator => graph.getByRole("slider", { name: `EQ ${name}`, exact: true });
  await expect(point("Mid 1")).toBeVisible();
  const value = async (parameterId: string): Promise<number> => {
    const { parameter } = await agent.call("device.getParameter", { deviceId, parameterId });
    if (parameter.value === undefined) throw new Error(`${parameterId} has no plain value`);
    return parameter.value;
  };
  const centre = async (name: string): Promise<{ x: number; y: number }> => {
    const box = await point(name).boundingBox();
    if (box === null) throw new Error(`${name} is not visible`);
    return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  };
  return { deviceId, device, graph, point, value, centre };
}

/** An audio track with an EQ, selected in the UI. */
async function eqPanel(page: Page, agent: EngineClient) {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Vocals" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "eq" });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  return { trackId: track.id, ...(await eqOf(page, agent, device.id)) };
}

async function set(agent: EngineClient, deviceId: string, values: Record<string, number>): Promise<void> {
  for (const [parameterId, value] of Object.entries(values)) {
    await agent.call("device.setParameter", { deviceId, parameterId, value });
  }
}

const newestStep = async (agent: EngineClient) => (await agent.call("edit.getHistory", {})).undoDescription;

let marks = 0;
/** Records an undo step with a name of its own, to tell what comes after it. */
async function mark(agent: EngineClient, trackId: string): Promise<string> {
  marks += 1;
  const label = `mark ${String(marks)}`;
  const commands = [{ method: "track.rename", params: { trackId, name: label } }];
  await agent.call("edit.batch", { label, commands });
  return label;
}

/** Exactly one undo step was recorded after `label`. The step stays undone if `undo`, else it is redone. */
async function expectOneStep(agent: EngineClient, label: string, undo = false): Promise<void> {
  await expect.poll(() => newestStep(agent)).toBe("device.setParameter");
  await agent.call("edit.undo", {});
  expect(await newestStep(agent)).toBe(label);
  if (!undo) await agent.call("edit.redo", {});
}

const textOf = async (agent: EngineClient, deviceId: string, parameterId: string): Promise<string> =>
  (await agent.call("device.getParameter", { deviceId, parameterId })).parameter.text;

test("T-163 AC1 the drawn curve is the response of a render within 0.5 dB at 12 frequencies", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, device } = await eqPanel(page, agent);
  await agent.call("clip.importAudio", { trackId, filePath: toneFile(folder, 3, TONES, 0.05), start: 0 });
  await set(agent, deviceId, {
    lowShelfFreq: 90,
    lowShelfGain: 6,
    mid1Freq: 420,
    mid1Gain: -9,
    mid1Q: 2,
    mid2Freq: 3000,
    mid2Gain: 5,
    highShelfFreq: 15000,
    highShelfGain: -12,
  });
  const render = async (name: string): Promise<string> => {
    const path = join(folder, name);
    await agent.call("project.render", { path, start: 0, end: 6, sampleRate: RATE });
    return path;
  };
  const wet = await render("wet.wav");
  await agent.call("device.setBypass", { deviceId, bypassed: true });
  const dry = await render("dry.wav");
  await agent.call("device.setBypass", { deviceId, bypassed: false });

  // The curve as it stands on the screen.
  const curve = device.getByTestId(`eq-curve-${deviceId}`);
  const drawn = await curve.evaluate((path, tones) => {
    const svg = path.closest("svg");
    if (svg === null) throw new Error("no svg");
    const { width, height } = svg.getBoundingClientRect();
    const points = [...(path.getAttribute("d") ?? "").matchAll(/[ML]([\d.]+) (-?[\d.]+)/g)].map((match) => ({
      x: Number(match[1]) / width,
      y: 1 - Number(match[2]) / height,
    }));
    return tones.map((hz) => {
      const x = Math.log(hz / 20) / Math.log(1000);
      const right = Math.max(
        1,
        points.findIndex((point) => point.x >= x - 1e-6),
      );
      const [a, b] = [points[right - 1], points[right]];
      if (a === undefined || b === undefined) throw new Error(`nothing drawn at ${String(hz)} Hz`);
      return -23 + 46 * (a.y + ((b.y - a.y) * (x - a.x)) / (b.x - a.x));
    });
  }, TONES);
  TONES.forEach((hz, index) => {
    const engine = levelIn(wet, hz) - levelIn(dry, hz);
    expect(
      Math.abs((drawn[index] ?? NaN) - engine),
      `${String(hz)} Hz: engine ${String(engine)}`,
    ).toBeLessThan(0.5);
  });
});

test("T-163 AC2 dragging a point changes frequency and gain live, as one undo step", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, device, graph, point, value, centre } = await eqPanel(page, agent);
  const start = { frequency: await value("mid1Freq"), gain: await value("mid1Gain") };
  const before = await mark(agent, trackId);
  const curve = device.getByTestId(`eq-curve-${deviceId}`);
  const flat = await curve.getAttribute("d");
  const { x, y } = await centre("Mid 1");

  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 90, y - 35, { steps: 8 });
  // Live, with the button still down: engine, numbers, curve and the point itself.
  await expect.poll(() => value("mid1Freq")).toBeLessThan(start.frequency / 2);
  await expect.poll(() => value("mid1Gain")).toBeGreaterThan(5);
  const text = (parameterId: string) => textOf(agent, deviceId, parameterId);
  // The last move may still be on its way to the engine: both sides are read until they agree.
  const agree = (shown: () => Promise<string | null>, engine: () => Promise<string>, what: string) =>
    expect
      .poll(async () => (await shown()) === (await engine()), { message: `${what} shows the engine's value` })
      .toBe(true);
  const joined = async (separator: string) =>
    [await text("mid1Freq"), await text("mid1Gain"), `Q ${await text("mid1Q")}`].join(separator);
  for (const id of ["mid1Freq", "mid1Gain"]) {
    const number = device.getByTestId(`parameter-${deviceId}-${id}`);
    await agree(
      () => number.textContent(),
      () => text(id),
      id,
    );
  }
  const readout = graph.locator(".graph-point-numbers:visible");
  await agree(
    () => readout.textContent(),
    async () => `Mid 1  ${await joined("  ")}`,
    "readout",
  );
  await agree(
    () => point("Mid 1").getAttribute("aria-valuetext"),
    () => joined(", "),
    "point",
  );
  expect(await curve.getAttribute("d")).not.toBe(flat);
  await expect.poll(async () => Math.abs((await centre("Mid 1")).x - (x - 90))).toBeLessThan(1);
  await expect.poll(async () => Math.abs((await centre("Mid 1")).y - (y - 35))).toBeLessThan(1);
  expect(await newestStep(agent)).toBe(before);
  await screenshot(page, "eq-drag.png");

  await page.mouse.up();
  await expectOneStep(agent, before);
  const end = { frequency: await value("mid1Freq"), gain: await value("mid1Gain") };
  await agent.call("edit.undo", {});
  expect({ frequency: await value("mid1Freq"), gain: await value("mid1Gain") }).toEqual(start);
  await expect.poll(async () => (await centre("Mid 1")).x).toBeCloseTo(x, 0); // the panel follows undo
  await agent.call("edit.redo", {});
  expect({ frequency: await value("mid1Freq"), gain: await value("mid1Gain") }).toEqual(end);

  // Past the edge of the graph the values stop at the limits of the parameters.
  const at = await centre("Mid 1");
  await page.mouse.move(at.x, at.y);
  await page.mouse.down();
  await page.mouse.move(at.x - 900, at.y + 400, { steps: 4 });
  await page.mouse.up();
  await expect.poll(() => value("mid1Freq")).toBe(20);
  await expect.poll(() => value("mid1Gain")).toBe(-20);
  await expect(graph).toBeVisible();
});

test("T-163 AC2 Shift is finer, the wheel turns Q, a double-click and Delete restore the band", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, graph, point, value, centre } = await eqPanel(page, agent);
  const defaults = [await value("mid2Freq"), await value("mid2Gain"), await value("mid2Q")];
  const read = async () => [await value("mid2Freq"), await value("mid2Gain"), await value("mid2Q")];
  const { x, y } = await centre("Mid 2");
  let before = await mark(agent, trackId);

  await page.keyboard.down("Shift");
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x, y - 40, { steps: 5 });
  await page.mouse.up();
  await page.keyboard.up("Shift");
  const height = await graph.locator(".graph-plot").evaluate((plot) => plot.clientHeight);
  await expect.poll(() => value("mid2Gain")).toBeCloseTo((4 / height) * 46, 0);
  expect(await value("mid2Gain")).toBeGreaterThan(0);
  await expectOneStep(agent, before);

  // The wheel over the point, and over the rest of the graph while the point is selected: one step each time.
  before = await mark(agent, trackId);
  await point("Mid 2").hover();
  await page.mouse.wheel(0, -100);
  await page.mouse.wheel(0, -100);
  await expectOneStep(agent, before);
  const q = await value("mid2Q");
  expect(q).toBeGreaterThan(defaults[2] ?? NaN);
  before = await mark(agent, trackId);
  await graph.hover({ position: { x: 60, y: 40 } });
  await page.mouse.wheel(0, 100);
  await expectOneStep(agent, before);
  expect(await value("mid2Q")).toBeLessThan(q);

  before = await mark(agent, trackId);
  await point("Mid 2").dblclick();
  await expect.poll(read).toEqual(defaults);
  await expectOneStep(agent, before, true);
  expect(await read()).not.toEqual(defaults);

  // The same from the keyboard: arrows along the axes, Page Up and Down for Q, Delete.
  await set(agent, deviceId, { mid2Freq: 1000, mid2Gain: 0, mid2Q: 1 });
  await expect(point("Mid 2")).toHaveAttribute("aria-valuenow", "1000");
  await point("Mid 2").focus();
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => value("mid2Freq")).toBe(1059); // a semitone
  await page.keyboard.press("ArrowDown");
  await expect.poll(() => value("mid2Gain")).toBe(-0.5);
  await page.keyboard.press("Shift+ArrowUp");
  await expect.poll(() => value("mid2Gain")).toBe(-0.4);
  await page.keyboard.press("PageDown");
  await expect.poll(() => value("mid2Q")).toBeLessThan(1);
  await page.keyboard.press("Delete");
  await expect.poll(read).toEqual(defaults);
});

test("T-163 AC2 a horizontal drag is one step, a drag back to the start and a lost connection leave none", async ({
  page,
  agent,
}) => {
  const connection = await controllableConnection(page);
  const { trackId, point, value, centre } = await eqPanel(page, agent);
  const start = await value("mid1Freq");
  const { x, y } = await centre("Mid 1");
  const before = await mark(agent, trackId);

  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 50, y, { steps: 4 });
  await page.mouse.up();
  await expect.poll(() => value("mid1Freq")).toBeLessThan(start);
  expect(await value("mid1Gain")).toBe(0);
  await expectOneStep(agent, before, true);
  await expect.poll(async () => (await centre("Mid 1")).x).toBeCloseTo(x, 0);

  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 50, y - 20, { steps: 4 });
  await expect.poll(() => value("mid1Gain")).toBeGreaterThan(2);
  await page.mouse.move(x, y, { steps: 4 });
  await page.mouse.up();
  await expect.poll(() => value("mid1Freq")).toBe(start);
  await expect.poll(() => value("mid1Gain")).toBe(0);
  expect(await newestStep(agent)).toBe(before);

  // The engine keeps the last values it got; the point shows them after the reconnect, still with the button down.
  await page.mouse.down();
  await page.mouse.move(x - 50, y - 20, { steps: 4 });
  await expect.poll(() => value("mid1Gain")).toBeGreaterThan(2);
  connection.setOffline(true);
  await expect(point("Mid 1")).toHaveAttribute("aria-disabled", "true");
  connection.setOffline(false);
  await expect(point("Mid 1")).toHaveAttribute("aria-disabled", "false");
  await page.mouse.move(x - 100, y + 20, { steps: 4 });
  await page.mouse.up();
  await expect(point("Mid 1")).toHaveAttribute("aria-valuenow", String(await value("mid1Freq")));
  expect(await value("mid1Gain")).toBeGreaterThan(2);
});

test("T-163 AC2 a value that was not dragged stays exact, and a drag back to the start leaves nothing", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, device, point, value, centre } = await eqPanel(page, agent);
  await set(agent, deviceId, { mid1Freq: 1234.56, mid1Gain: 4.33 });
  const start = { frequency: await value("mid1Freq"), gain: await value("mid1Gain") };
  await expect(point("Mid 1")).toHaveAttribute("aria-valuenow", String(start.frequency));
  const text = await textOf(agent, deviceId, "mid1Gain");
  const gain = device.getByTestId(`parameter-${deviceId}-mid1Gain`);
  await expect(gain).toHaveText(text);
  const read = async () => ({ frequency: await value("mid1Freq"), gain: await value("mid1Gain") });
  const { x, y } = await centre("Mid 1");
  let before = await mark(agent, trackId);

  // Sideways, then up and down: only the value of that direction changes.
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 40, y, { steps: 4 });
  await page.mouse.up();
  await expectOneStep(agent, before);
  expect((await read()).frequency).toBeLessThan(start.frequency);
  expect((await read()).gain).toBe(start.gain);
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await centre("Mid 1")).x).toBeCloseTo(x, 1);
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x, y - 20, { steps: 4 });
  await page.mouse.up();
  await expectOneStep(agent, before);
  expect((await read()).frequency).toBe(start.frequency);
  expect((await read()).gain).toBeGreaterThan(start.gain);
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await centre("Mid 1")).y).toBeCloseTo(y, 1);

  // Away and back to the start: a point, a slider, and a slider and a knob of the mixer.
  await agent.call("mixer.setVolume", { trackId, volumeDb: -7.123 });
  await agent.call("mixer.setPan", { trackId, pan: 0.1234 });
  const mixer = async () => {
    const track = (await agent.call("project.get", {})).tracks.find(({ id }) => id === trackId);
    return { volumeDb: track?.volumeDb, pan: track?.pan };
  };
  const mixed = await mixer();
  const volume = page.getByTestId(`track-volume-${trackId}`);
  await expect(volume).toHaveAttribute("aria-valuenow", String(mixed.volumeDb));
  await expect(page.getByTestId(`track-pan-${trackId}`)).toHaveAttribute("aria-valuenow", String(mixed.pan));
  for (const control of [
    point("Mid 1"),
    gain,
    device.getByTestId(`parameter-${deviceId}-mid1Freq`),
    volume,
    page.getByTestId(`track-pan-${trackId}`),
  ]) {
    before = await mark(agent, trackId);
    const box = await control.boundingBox();
    if (box === null) throw new Error("control not visible");
    const [cx, cy] = [box.x + box.width / 2, box.y + box.height / 2];
    const all = async () => ({ ...(await read()), ...(await mixer()) });
    await page.mouse.move(cx, cy);
    await page.mouse.down();
    await page.mouse.move(cx + 12, cy - 12, { steps: 4 });
    await expect.poll(all).not.toEqual({ ...start, ...mixed }); // live
    await page.mouse.move(cx, cy, { steps: 4 });
    await expect.poll(all).toEqual({ ...start, ...mixed });
    await page.mouse.up();
    await page.waitForTimeout(150); // the last calls; nothing tells that they arrived, as they change nothing
    expect(await all()).toEqual({ ...start, ...mixed });
    expect(await newestStep(agent)).toBe(before);
  }
});

test("T-163 AC2 a resting value stays in the drag while the other one moves", async ({ page, agent }) => {
  // The page's clock jumps ahead; the engine's does not (its idle rule: GestureTests.cpp, "T-163 AC2 two gestures").
  await page.clock.install();
  const calls: { parameterId: string; phase: string; value: number }[] = [];
  page.on("websocket", (socket) =>
    socket.on("framesent", ({ payload }) => {
      const { method, params } = JSON.parse(String(payload)) as {
        method: string;
        params: { parameterId: string; value: number; gesture?: { phase: string } };
      };
      if (method !== "device.setParameter" || params.gesture === undefined) return;
      calls.push({ parameterId: params.parameterId, phase: params.gesture.phase, value: params.value });
    }),
  );
  const { trackId, value, centre } = await eqPanel(page, agent);
  const { x, y } = await centre("Mid 1");
  const before = await mark(agent, trackId);
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 20, y - 20, { steps: 4 });
  await expect.poll(() => value("mid1Gain")).toBeGreaterThan(2);
  await page.waitForTimeout(150); // the last live values
  const gain = await value("mid1Gain");
  for (let i = 1; i <= 4; i += 1) {
    calls.length = 0;
    await page.clock.fastForward(10_000);
    await page.mouse.move(x - 20 - 5 * i, y - 20);
    await expect
      .poll(() => calls.filter(({ parameterId }) => parameterId === "mid1Gain"))
      .toEqual([{ parameterId: "mid1Gain", phase: "update", value: gain }]);
    await expect.poll(() => calls.some(({ parameterId }) => parameterId === "mid1Freq")).toBe(true);
  }
  await page.mouse.up();
  await expectOneStep(agent, before, true);
  expect(await value("mid1Gain")).toBe(0);
});

test("T-163 AC2 points that hide each other are reached by their names and with Tab", async ({
  page,
  agent,
}) => {
  const { deviceId, device, point, value, centre } = await eqPanel(page, agent);
  await set(agent, deviceId, { mid1Freq: 1000, mid2Freq: 1000, mid1Gain: 4, mid2Gain: 4 });
  await expect(point("Mid 1")).toHaveAttribute("aria-valuenow", "1000");
  await expect(point("Mid 2")).toHaveAttribute("aria-valuenow", "1000");
  const { x, y } = await centre("Mid 1");
  const drag = async (dx: number): Promise<void> => {
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(x + dx, y, { steps: 3 });
    await page.mouse.up();
  };
  await device.getByRole("button", { name: "Mid 1", exact: true }).click();
  await expect(point("Mid 1")).toBeFocused();
  await drag(-40);
  await expect.poll(() => value("mid1Freq")).toBeLessThan(900);
  expect(await value("mid2Freq")).toBe(1000);
  await agent.call("edit.undo", {});
  await expect(point("Mid 1")).toHaveAttribute("aria-valuenow", "1000");
  await page.keyboard.press("Tab");
  await expect(point("Mid 2")).toBeFocused();
  await drag(40);
  await expect.poll(() => value("mid2Freq")).toBeGreaterThan(1100);
  expect(await value("mid1Freq")).toBe(1000);
});

test("T-163 value keys and the wheel do nothing while the mouse button is held", async ({ page, agent }) => {
  const { trackId, deviceId, device, point, value, centre } = await eqPanel(page, agent);
  let before = await mark(agent, trackId);
  const keys = ["ArrowUp", "PageDown", "Home", "Delete", "Enter"];

  // A shared slider (review finding 7 of T-161).
  const slider = device.getByTestId(`parameter-${deviceId}-mid1Gain`);
  const box = await slider.boundingBox();
  if (box === null) throw new Error("slider not visible");
  await page.mouse.move(box.x + 20, box.y + 8);
  await page.mouse.down();
  await page.mouse.move(box.x + 30, box.y + 8, { steps: 3 });
  await expect.poll(() => value("mid1Gain")).toBeGreaterThan(0);
  await page.waitForTimeout(200); // the last live value
  const held = await value("mid1Gain");
  for (const key of keys) await page.keyboard.press(key);
  await page.mouse.wheel(0, -100);
  await page.waitForTimeout(400); // longer than the rest that ends a wheel gesture
  expect(await value("mid1Gain")).toBe(held);
  expect(await newestStep(agent)).toBe(before);
  await page.mouse.up();
  await expectOneStep(agent, before);
  expect(await value("mid1Gain")).toBe(held);
  await expect(page.getByRole("textbox", { name: /value$/ })).toHaveCount(0);

  // A point of the graph.
  const { x, y } = await centre("Mid 2");
  const q = await value("mid2Q");
  before = await mark(agent, trackId);
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 30, y - 20, { steps: 3 });
  await expect(point("Mid 2")).toHaveAttribute("data-dragging", "true");
  await expect.poll(() => value("mid2Gain")).toBeGreaterThan(3);
  await page.waitForTimeout(200); // the last live value
  const point2 = [await value("mid2Freq"), await value("mid2Gain")];
  for (const key of keys) await page.keyboard.press(key);
  await page.mouse.wheel(0, -100);
  await page.waitForTimeout(400);
  expect([await value("mid2Freq"), await value("mid2Gain"), await value("mid2Q")]).toEqual([...point2, q]);
  expect(await newestStep(agent)).toBe(before);
  await page.mouse.up();
  await expectOneStep(agent, before);
  expect([await value("mid2Freq"), await value("mid2Gain"), await value("mid2Q")]).toEqual([...point2, q]);

  // The controls work again after the release.
  await page.keyboard.press("PageUp");
  await expect.poll(() => value("mid2Q")).toBeGreaterThan(q);
});

/** What the page has sent and received about live data. */
function watchTraffic(page: Page) {
  const watched = new Set<string>();
  const traffic = { watched, sent: [] as string[], messages: 0 };
  page.on("websocket", (socket) => {
    watched.clear(); // the engine ends the watches of a closed connection
    socket.on("framesent", ({ payload }) => {
      const { method, params } = JSON.parse(String(payload)) as {
        method: string;
        params: { deviceId?: string };
      };
      if (method !== "live.watch" && method !== "live.unwatch") return;
      traffic.sent.push(method);
      if (method === "live.watch") watched.add(params.deviceId ?? "");
      else watched.delete(params.deviceId ?? "");
    });
    socket.on("framereceived", ({ payload }) => {
      if (String(payload).includes('"method":"live.data"')) traffic.messages += 1;
    });
  });
  return traffic;
}

/** Number of painted pixels of the spectrum, and a number that changes with the picture. */
const picture = (canvas: Locator) =>
  canvas.evaluate((element: HTMLCanvasElement) => {
    const { width, height } = element;
    const data = element.getContext("2d")?.getImageData(0, 0, width, height).data ?? [];
    let [painted, sum] = [0, 0];
    for (let i = 3; i < data.length; i += 4) {
      const alpha = data[i] ?? 0;
      if (alpha > 0) painted += 1;
      sum = (sum * 31 + alpha) % 1_000_000_007;
    }
    return { painted, sum };
  });

/** Loops 2 s of changing sound on the track. */
async function loopSound(agent: EngineClient, trackId: string): Promise<void> {
  const seconds = 2;
  const path = toneFile(folder, seconds, [55, 220, 221, 1000, 1003, 6000, 6001], 0.1);
  await agent.call("clip.importAudio", { trackId, filePath: path, start: 0 });
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 4 });
  await agent.call("transport.play", {});
}

test("T-163 AC3 the spectrum moves during playback without React, and its subscription ends with the panel", async ({
  page,
  agent,
}) => {
  const traffic = watchTraffic(page);
  const { trackId, deviceId, device, graph } = await eqPanel(page, agent);
  const canvas = device.getByTestId(`spectrum-${deviceId}`);
  await expect.poll(() => [...traffic.watched]).toEqual([deviceId]);
  expect((await picture(canvas)).painted).toBe(0); // silence
  await set(agent, deviceId, {
    mid1Freq: 1000,
    mid1Gain: 12,
    mid1Q: 2,
    highShelfFreq: 5000,
    highShelfGain: -15,
  });
  await loopSound(agent, trackId);
  await expect.poll(async () => (await picture(canvas)).painted).toBeGreaterThan(500);
  await page.waitForTimeout(500);
  await screenshot(page, "eq-playing.png");

  // Drawn on the canvas only: nothing in the graph's DOM changes while it moves.
  await graph.evaluate((element) => {
    const changes = { count: 0 };
    new MutationObserver((records) => {
      changes.count += records.length;
    }).observe(element, { subtree: true, childList: true, attributes: true, characterData: true });
    Object.assign(window, { graphChanges: changes });
  });
  const pictures = new Set<number>();
  for (let i = 0; i < 10; i += 1) {
    pictures.add((await picture(canvas)).sum);
    await page.waitForTimeout(100);
  }
  expect(pictures.size).toBeGreaterThan(5);
  const changes = () =>
    page.evaluate(() => (window as unknown as { graphChanges: { count: number } }).graphChanges.count);
  expect(await changes()).toBe(0);

  // Another height of the detail view: the spectrum goes on in the new size, in the same subscription.
  const sent = [...traffic.sent];
  const splitter = await page.getByTestId("splitter-detail").boundingBox();
  if (splitter === null) throw new Error("no splitter");
  const [sx, sy] = [splitter.x + splitter.width / 2, splitter.y + splitter.height / 2];
  const heightOf = () => canvas.evaluate((element: HTMLCanvasElement) => element.height);
  const height = await heightOf();
  await page.mouse.move(sx, sy);
  await page.mouse.down();
  for (let i = 1; i <= 20; i += 1) {
    await page.mouse.move(sx, sy - 3 * i);
    await page.waitForTimeout(20);
    expect((await picture(canvas)).painted).toBeGreaterThan(500);
  }
  await page.mouse.up();
  await expect.poll(heightOf).toBeGreaterThan(height + 40);
  await expect
    .poll(() => canvas.evaluate((element: HTMLCanvasElement) => element.height - element.clientHeight))
    .toBe(0);
  expect(traffic.sent).toEqual(sent);

  // Every way to close the panel ends the subscription, and opening it starts it again.
  const expectClosed = async (): Promise<void> => {
    await expect.poll(() => traffic.watched.size).toBe(0);
    await page.waitForTimeout(150); // messages on their way
    const { messages } = traffic;
    await page.waitForTimeout(400);
    expect(traffic.messages).toBe(messages);
  };
  const expectOpen = async (): Promise<void> => {
    await expect.poll(() => [...traffic.watched]).toEqual([deviceId]);
    await expect.poll(async () => (await picture(canvas)).painted).toBeGreaterThan(500);
  };
  const fold = device.getByRole("button", { name: "Show EQ panel" });
  await fold.click();
  await expectClosed();
  await fold.click();
  await expectOpen();
  await page.getByRole("tab", { name: "Mixer" }).click();
  await expectClosed();
  await page.getByRole("tab", { name: "Detail" }).click();
  await expectOpen();

  // After the end of the sound the spectrum falls to nothing.
  await agent.call("transport.stop", {});
  await expect.poll(async () => (await picture(canvas)).painted, { timeout: 10_000 }).toBe(0);
  await agent.call("transport.play", {});
  await expectOpen();
  await agent.call("track.delete", { trackId });
  await expect(device).toHaveCount(0);
  await expectClosed();
  await agent.call("transport.stop", {});
});

test("T-163 AC3 no live data for a panel nobody sees; it returns after a reconnect and an A/B switch", async ({
  page,
  agent,
}) => {
  const connection = await controllableConnection(page);
  const traffic = watchTraffic(page);
  const { trackId, deviceId, device } = await eqPanel(page, agent);
  await loopSound(agent, trackId);
  const canvas = device.getByTestId(`spectrum-${deviceId}`);
  const expectMoving = async (): Promise<void> => {
    await expect.poll(async () => (await picture(canvas)).painted, { timeout: 10_000 }).toBeGreaterThan(500);
  };
  await expectMoving();

  // A hidden page (minimized window, other tab).
  const hide = (hidden: boolean) =>
    page.evaluate((value) => {
      Object.defineProperty(document, "hidden", { configurable: true, get: () => value });
      document.dispatchEvent(new Event("visibilitychange"));
    }, hidden);
  await hide(true);
  await expect.poll(() => traffic.watched.size).toBe(0);
  await hide(false);
  await expect.poll(() => traffic.watched.size).toBe(1);
  await expectMoving();

  // Scrolled out of the chain.
  for (const pluginId of ["compressor", "reverb", "delay", "chorus", "filter"]) {
    await agent.call("device.addEffect", { trackId, pluginId });
  }
  await expect(device.locator("..").getByRole("listitem")).toHaveCount(6);
  const list = device.locator("..");
  await list.evaluate((element) => element.scrollTo({ left: element.scrollWidth }));
  await expect.poll(() => traffic.watched.size).toBe(0);
  await list.evaluate((element) => element.scrollTo({ left: 0 }));
  await expect.poll(() => traffic.watched.size).toBe(1);
  await expectMoving();

  // Without a connection the spectrum falls; after the reconnect it moves again.
  connection.setOffline(true);
  await expect.poll(async () => (await picture(canvas)).painted, { timeout: 10_000 }).toBe(0);
  connection.setOffline(false);
  await expectMoving();
  const { messages } = traffic;
  await expect.poll(() => traffic.messages).toBeGreaterThan(messages + 5);

  // Another state of the project has the same device: the engine ended the watch, the panel starts it again.
  await agent.call("project.save", { path: join(folder, "ab.vibe") });
  const { version: a } = await agent.call("version.save", { name: "A" });
  await set(agent, deviceId, { mid1Gain: 6 });
  const { version: b } = await agent.call("version.save", { name: "B" });
  await agent.call("version.setAB", { a: a.id, b: b.id });
  await agent.call("version.toggleAB", {});
  await agent.call("transport.play", {});
  const after = traffic.messages;
  await expect.poll(() => traffic.messages, { timeout: 10_000 }).toBeGreaterThan(after + 10);
  await expectMoving();
  await agent.call("transport.stop", {});
});

test("T-163 the panel works on a return, a group and the master, and follows an agent and undo", async ({
  page,
  agent,
}) => {
  const { track: bus } = await agent.call("track.create", { kind: "return", name: "Room" });
  const { track: child } = await agent.call("track.create", { kind: "audio", name: "Bass" });
  const { group } = await agent.call("track.group", { trackIds: [child.id], name: "Rhythm" });
  const eqs: { name: string; deviceId: string }[] = [];
  for (const [name, trackId] of [
    ["Room", bus.id],
    ["Rhythm", group.id],
    ["Master", "master"],
  ] as const) {
    const { device } = await agent.call("device.addEffect", { trackId, pluginId: "eq" });
    eqs.push({ name, deviceId: device.id });
  }
  await openUi(page);
  await page.getByRole("tab", { name: "Mixer" }).click();
  for (const { name, deviceId } of eqs) {
    await page.getByRole("tab", { name: "Mixer" }).click();
    await page.getByRole("button", { name: `${name} devices` }).click();
    const { device, point, value, centre } = await eqOf(page, agent, deviceId);
    // Everything the generic list has: one slider for each parameter.
    const { parameters } = await agent.call("device.listParameters", { deviceId });
    for (const { id } of parameters) {
      await expect(device.getByTestId(`parameter-${deviceId}-${id}`)).toBeVisible();
    }
    const { x, y } = await centre("High shelf");
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(x - 40, y + 30, { steps: 4 });
    await page.mouse.up();
    await expect.poll(() => value("highShelfGain")).toBeLessThan(-5);

    const position = await centre("Low shelf");
    await set(agent, deviceId, { lowShelfFreq: 300, lowShelfGain: 10 });
    await expect.poll(async () => (await centre("Low shelf")).x).toBeGreaterThan(position.x + 20);
    await expect.poll(async () => (await centre("Low shelf")).y).toBeLessThan(position.y - 20);
    await agent.call("edit.undo", {});
    await agent.call("edit.undo", {});
    await expect.poll(() => centre("Low shelf")).toEqual(position);
    await expect(point("Low shelf")).toHaveAttribute("aria-valuenow", "80");
  }
  await screenshot(page, "eq-master.png");
  const last = eqs[eqs.length - 1]?.deviceId ?? "";
  await agent.call("device.setBypass", { deviceId: last, bypassed: true });
  await expect(page.getByTestId(`device-${last}`)).toHaveAttribute("data-bypassed", "true");
  await screenshot(page.getByTestId(`device-${last}`), "eq-bypassed.png");
});
