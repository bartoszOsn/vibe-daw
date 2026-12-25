// T-165: the panels of delay, reverb and chorus. AC1 the drawn repeats of the delay against a render of the engine, with
// sync, at several tempos; AC2 a drag in each of the three graphs, live and one undo step. Also what the delay's panel
// says about its two times, agent, undo and the keyboard. The formulas at other settings, against
// measurements: test/timeEffects.test.ts.
import { mkdirSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { chorusDelayMs } from "../src/panels/chorus/chorusWave";
import { decayDb, decayMs, HIGH_HZ, LOW_HZ } from "../src/panels/reverb/reverbDecay";
import { expect, openUi, test } from "./fixtures";
import { drawnValues, expectOneStep, mark, newestStep, RATE, set, toneFile } from "./panelHelpers";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-165");

async function screenshot(page: Page, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, name) });
}

let folder = "";
test.beforeAll(() => {
  folder = mkdtempSync(join(tmpdir(), "vibe-panels-"));
});
test.afterAll(() => rmSync(folder, { recursive: true, force: true }));

/** An audio track with one effect, selected in the UI. */
async function openPanel(page: Page, agent: EngineClient, pluginId: "delay" | "reverb" | "chorus") {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Keys" });
  const { device: added } = await agent.call("device.addEffect", { trackId: track.id, pluginId });
  const deviceId = added.id;
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const device = page.getByTestId(`device-${deviceId}`);
  await expect(device.locator(".graph-plot")).toBeVisible();
  const point = (name: string): Locator =>
    device.getByRole("slider", { name: `${added.name} ${name}`, exact: true });
  const centre = async (name: string): Promise<{ x: number; y: number }> => {
    const box = await point(name).boundingBox();
    if (box === null) throw new Error(`${name} is not visible`);
    return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  };
  const value = async (parameterId: string): Promise<number> => {
    const { parameter } = await agent.call("device.getParameter", { deviceId, parameterId });
    if (parameter.value === undefined) throw new Error(`${parameterId} has no plain value`);
    return parameter.value;
  };
  const plot = async () => {
    const box = await device.locator(".graph-plot").boundingBox();
    if (box === null) throw new Error("no graph");
    return box;
  };
  /** Milliseconds per pixel, from the last labelled line of the time axis. */
  const msPerPx = (): Promise<number> =>
    device.locator(".graph-plot").evaluate((element) => {
      const lines = element.querySelectorAll<HTMLElement>('.graph-line-x[data-labelled="true"]');
      const line = lines[lines.length - 1];
      const [, number, unit] = /([\d.]+) (ms|s)$/.exec(line?.textContent ?? "") ?? [];
      if (line === undefined || number === undefined) throw new Error("no time on the axis");
      const x = line.getBoundingClientRect().left - element.getBoundingClientRect().left;
      return (Number(number) * (unit === "s" ? 1000 : 1)) / x;
    });
  const caption = device.getByTestId("panel-caption");
  return { trackId: track.id, deviceId, device, point, centre, value, plot, msPerPx, caption };
}

type Panel = Awaited<ReturnType<typeof openPanel>>;

/** Presses at `from`, moves by (dx, dy) and keeps the button down. */
async function dragBy(page: Page, from: { x: number; y: number }, dx: number, dy: number): Promise<void> {
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(from.x + dx, from.y + dy, { steps: 8 });
}

/** The point stands within 1.5 px of a place. */
const expectAt = (panel: Panel, name: string, x: number, y: number) =>
  expect
    .poll(async () => {
      const at = await panel.centre(name);
      return Math.max(Math.abs(at.x - x), Math.abs(at.y - y));
    })
    .toBeLessThan(1.5);

/** Time (ms) and level (dB) of every drawn repeat, read from the screen. */
async function drawnRepeats(panel: Panel): Promise<{ ms: number; db: number }[]> {
  const path = panel.device.getByTestId(`delay-repeats-${panel.deviceId}`);
  const [d, { height }, scale] = [
    (await path.getAttribute("d")) ?? "",
    await panel.plot(),
    await panel.msPerPx(),
  ];
  return [...d.matchAll(/M([\d.]+) [\d.]+V([\d.]+)/g)].map(([, x, y]) => ({
    ms: Number(x) * scale,
    db: (-60 * Number(y)) / height,
  }));
}

/** The same from a render of a click at 0 s, down to -60 dB. */
async function renderedRepeats(agent: EngineClient, name: string): Promise<{ ms: number; db: number }[]> {
  const path = join(folder, name);
  await agent.call("project.render", { path, start: 0, end: 16, sampleRate: RATE });
  const file = readFileSync(path);
  const data = file.indexOf("data", 12, "latin1");
  const samples = Array.from({ length: file.readUInt32LE(data + 4) / 8 }, (_, i) =>
    file.readFloatLE(data + 8 + i * 8),
  );
  const repeats: { ms: number; db: number }[] = [];
  for (let i = 0; i < samples.length; i += 1) {
    if (Math.abs(samples[i] ?? 0) < CLICK * 1e-3) continue;
    // A time between two samples is spread over both.
    const level = (samples[i] ?? 0) + (samples[i + 1] ?? 0);
    repeats.push({ ms: (i * 1000) / RATE, db: 20 * Math.log10(level / CLICK) });
    i += 2;
  }
  return repeats.slice(1); // without the dry click
}
const CLICK = 0.5;

test("T-165 AC1 the delay's repeats are drawn at the engine's times and move with the tempo when synced", async ({
  page,
  agent,
}) => {
  test.setTimeout(60_000);
  const panel = await openPanel(page, agent, "delay");
  const { trackId, deviceId, device, caption } = panel;
  // A click: a tone of 12 kHz is 1 at its second sample, and the envelope leaves only that one.
  const filePath = toneFile(folder, 1, [12000], CLICK, (time) => (time > 0 && time < 1.5 / RATE ? 1 : 0));
  await agent.call("clip.importAudio", { trackId, filePath, start: 0 });
  await set(agent, deviceId, { mix: 50, feedback: 60, time: 180 });

  const compare = async (name: string, every: number): Promise<void> => {
    await expect(caption).toContainText(`${String(every)} ms`);
    const engine = await renderedRepeats(agent, `${name}.wav`);
    const drawn = await drawnRepeats(panel);
    expect(drawn.length, name).toBeGreaterThanOrEqual(4);
    const pixel = await panel.msPerPx();
    drawn.forEach(({ ms, db }, index) => {
      const played = engine[index];
      if (played === undefined) throw new Error(`${name}: repeat ${String(index + 1)} is not in the render`);
      expect(Math.abs(ms - played.ms), `${name}, repeat ${String(index + 1)}`).toBeLessThan(pixel);
      expect(Math.abs(db - played.db), `${name}, level ${String(index + 1)}`).toBeLessThan(0.5);
    });
  };
  // Off: the time counts, whatever the tempo is.
  await compare("time", 180);
  await agent.call("transport.setTempo", { tempoBpm: 90 });
  await compare("time at 90", 180);

  // On: 1/8 at 90, 120 and 75 BPM.
  await device.getByRole("switch", { name: "Delay Sync" }).click();
  await compare("90", 333.3);
  const pictures = new Set([await device.locator(".graph-plot").innerHTML()]);
  for (const [bpm, every] of [
    [120, 250],
    [75, 400],
  ] as const) {
    await agent.call("transport.setTempo", { tempoBpm: bpm });
    await compare(String(bpm), every);
    pictures.add(await device.locator(".graph-plot").innerHTML());
  }
  expect(pictures.size).toBe(3);
  await device.getByRole("combobox", { name: "Delay Note value" }).selectOption("1/16 dotted");
  await compare("dotted", 300);
  await expect(device.locator('.graph-line-x[data-labelled="true"]').nth(1)).toHaveText(
    /^1\/\d+ · [\d.]+ m?s$/,
  );
  await screenshot(page, "delay-synced.png");
});

test("T-165 the delay says which of time and note value counts, and the time of the note value", async ({
  page,
  agent,
}) => {
  const { deviceId, device, caption, value } = await openPanel(page, agent, "delay");
  const row = (parameterId: string): Locator =>
    device
      .locator(".device-parameter")
      .filter({ has: page.getByTestId(`parameter-${deviceId}-${parameterId}`) });
  await expect(caption).toHaveText("Repeats every 250 ms");
  await expect(row("noteValue")).toHaveAttribute("data-unused", "true");
  await expect(row("time")).not.toHaveAttribute("data-unused");
  await expect(device.getByRole("slider", { name: "Delay Time point" })).toBeVisible();
  await screenshot(page, "delay-time.png");

  await set(agent, deviceId, { sync: 1, noteValue: 7 });
  await expect(caption).toHaveText("Repeats every 1/4 dotted = 750 ms at 120 BPM");
  await expect(row("time")).toHaveAttribute("data-unused", "true");
  await expect(row("time")).toHaveCSS("opacity", "0.45");
  await expect(row("noteValue")).not.toHaveAttribute("data-unused");
  await expect(device.getByRole("slider", { name: "Delay Note value point" })).toBeVisible();
  await agent.call("transport.setTempo", { tempoBpm: 87.5 });
  await expect(caption).toHaveText("Repeats every 1/4 dotted = 1.03 s at 87.5 BPM");
  // The dimmed value is kept, and can be prepared.
  expect(await value("time")).toBe(250);
  await expect(device.getByRole("slider", { name: "Delay Time", exact: true })).toHaveAttribute(
    "aria-disabled",
    "false",
  );
  await agent.call("edit.undo", {});
  await agent.call("edit.undo", {});
  await agent.call("edit.undo", {});
  await expect(caption).toHaveText("Repeats every 250 ms");
});

test("T-165 AC2 dragging the delay's points changes time, note value and feedback, one undo step each", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent, "delay");
  const { trackId, deviceId, device, value, centre, point } = panel;
  const repeats = device.getByTestId(`delay-repeats-${deviceId}`);

  // The time follows the pointer; the axis rests until the release.
  let before = await mark(agent, trackId);
  let first = await repeats.getAttribute("d");
  let at = await centre("Time point");
  const scale = await panel.msPerPx();
  await dragBy(page, at, 60, -5);
  await expect.poll(async () => Math.abs((await value("time")) - (250 + 60 * scale))).toBeLessThan(0.5);
  expect(await repeats.getAttribute("d")).not.toBe(first);
  await expectAt(panel, "Time point", at.x + 60, at.y);
  expect(await newestStep(agent)).toBe(before);
  await screenshot(page, "delay-drag.png");
  // On to the right, outside the graph, up to the longest time, and back.
  await page.mouse.move(at.x + 700, at.y, { steps: 8 });
  await expect.poll(() => value("time")).toBe(2000);
  await page.mouse.move(at.x + 30, at.y, { steps: 8 });
  await page.mouse.up();
  await expect.poll(async () => Math.abs((await value("time")) - (250 + 30 * scale))).toBeLessThan(0.5);
  await expectOneStep(agent, before, true);
  expect(await value("time")).toBe(250);
  await expect(repeats).toHaveAttribute("d", first ?? "");

  // Feedback: the height of the graph is the whole range, up for more.
  before = await mark(agent, trackId);
  first = await repeats.getAttribute("d");
  await dragBy(page, await centre("Feedback point"), 4, -30);
  const { height } = await panel.plot();
  await expect.poll(() => value("feedback")).toBe(Math.round(35 + (30 / height) * 95));
  expect(await repeats.getAttribute("d")).not.toBe(first);
  await page.mouse.up();
  await expectOneStep(agent, before, true);
  expect(await value("feedback")).toBe(35);

  // Synced, the same drag goes from note value to note value.
  await set(agent, deviceId, { sync: 1 });
  await expect(point("Note value point")).toBeVisible();
  before = await mark(agent, trackId);
  at = await centre("Note value point");
  await dragBy(page, at, 250 / scale + 3, 0); // 1/8 + 250 ms = 1/4
  await expect.poll(() => value("noteValue")).toBe(6);
  await expectAt(panel, "Note value point", at.x + 250 / scale, at.y);
  await expect(point("Note value point")).toHaveAttribute("aria-valuetext", "1/4");
  await screenshot(page, "delay-note-drag.png");
  await page.mouse.up();
  await expectOneStep(agent, before, true);
  expect(await value("noteValue")).toBe(9);
  expect(await value("time")).toBe(250);

  // Keys and wheel: longer and shorter by one note value.
  await expect(point("Note value point")).toHaveAttribute("aria-valuetext", "1/8");
  await point("Note value point").focus();
  for (const [press, note] of [
    ["ArrowRight", 8],
    ["ArrowDown", 9],
    ["ArrowLeft", 13],
    ["End", 1],
    ["Home", 17],
  ] as const) {
    await page.keyboard.press(press);
    await expect.poll(() => value("noteValue"), press).toBe(note);
    await expect(point("Note value point")).toHaveAttribute("aria-valuenow", String(note));
  }
  before = await mark(agent, trackId);
  await point("Note value point").hover();
  await page.mouse.wheel(0, -100);
  await expectOneStep(agent, before);
  expect(await value("noteValue")).toBe(15); // from 1/32 triplet to 1/32
});

test("T-165 switching sync during a drag ends the drag and leaves the other value alone", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent, "delay");
  const { deviceId, device, value, centre, point, caption } = panel;
  await dragBy(page, await centre("Time point"), 30, 0);
  await expect.poll(() => value("time")).toBeGreaterThan(300);
  await set(agent, deviceId, { sync: 1 });
  await expect(point("Note value point")).toBeVisible();
  await page.mouse.move(700, 500, { steps: 4 });
  await page.mouse.up();
  expect(await value("noteValue")).toBe(9);
  expect(await value("time")).toBeGreaterThan(300);
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
  // The next drag works.
  await dragBy(page, await centre("Note value point"), 60, 0);
  await page.mouse.up();
  await expect.poll(() => value("noteValue")).not.toBe(9);
  await expect(caption).toContainText("at 120 BPM");

  // The panel shows what the engine has: no value of an interrupted drag stays.
  const expectShown = async (text: string, every: number): Promise<void> => {
    await expect(caption).toHaveText(text);
    await expect
      .poll(async () => {
        const pixel = await panel.msPerPx();
        const repeats = await drawnRepeats(panel);
        return Math.max(...repeats.map(({ ms }, i) => Math.abs(ms - (i + 1) * every) / pixel));
      })
      .toBeLessThan(1);
  };
  await set(agent, deviceId, { time: 700, sync: 0 });
  await expect(device.getByRole("slider", { name: "Delay Time", exact: true })).toHaveAttribute(
    "aria-valuetext",
    /^700(\.0)? ms$/,
  );
  await expectShown("Repeats every 700 ms", 700);
  await set(agent, deviceId, { time: 900 });
  await expectShown("Repeats every 900 ms", 900);

  // The same with the note value, when sync is switched off.
  await set(agent, deviceId, { sync: 1, noteValue: 9 });
  await expect(caption).toContainText("1/8 = 250 ms");
  await dragBy(page, await centre("Note value point"), 60, 0);
  await expect.poll(() => value("noteValue")).not.toBe(9);
  await set(agent, deviceId, { sync: 0 });
  await expect(point("Time point")).toBeVisible();
  await page.mouse.up();
  await set(agent, deviceId, { noteValue: 6, sync: 1 });
  await expectShown("Repeats every 1/4 = 500 ms at 120 BPM", 500);
});

test("T-165 AC2 dragging the reverb's points changes size and damping, and the curves are the engine's decay", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent, "reverb");
  const { trackId, deviceId, device, value, centre, caption } = panel;
  const low = device.getByTestId(`reverb-low-${deviceId}`);
  const high = device.getByTestId(`reverb-high-${deviceId}`);
  /** Both drawn curves against the formula that is tested on the engine. */
  const expectDrawn = async (): Promise<void> => {
    for (const [curve, hz] of [
      [low, LOW_HZ],
      [high, HIGH_HZ],
    ] as const) {
      await expect
        .poll(async () => {
          const settings = { size: await value("size"), damping: await value("damping") };
          const length = (await panel.msPerPx()) * (await panel.plot()).width;
          const drawn = await drawnValues(curve, [0.1, 0.3, 0.5], [-72, 0]);
          return Math.max(
            ...drawn.map((db, i) =>
              Math.abs(db - decayDb(settings, hz, RATE, length * ([0.1, 0.3, 0.5][i] ?? 0))),
            ),
          );
        })
        .toBeLessThan(0.5);
    }
  };
  await expectDrawn();

  let before = await mark(agent, trackId);
  const [firstLow, firstHigh] = [await low.getAttribute("d"), await high.getAttribute("d")];
  let at = await centre("Size point");
  await dragBy(page, at, -80, 6);
  await expect.poll(() => value("size")).toBeLessThan(40);
  await expectDrawn();
  await expectAt(panel, "Size point", at.x - 80, at.y);
  expect(await newestStep(agent)).toBe(before);
  // Far outside the graph the size reaches its end.
  await page.mouse.move(at.x + 900, at.y, { steps: 4 });
  await page.mouse.move(at.x + 40, at.y, { steps: 4 });
  await expect.poll(() => value("size")).toBeGreaterThan(52);
  await expectAt(panel, "Size point", at.x + 40, at.y);
  await expectDrawn();
  await expect(panel.point("Size point")).toHaveAttribute(
    "aria-valuetext",
    `${String(await value("size"))} %`,
  );
  await screenshot(page, "reverb-size-drag.png");
  await page.mouse.up();
  await expectDrawn();
  await expectOneStep(agent, before, true);
  expect(await value("size")).toBe(50);
  await expect(low).toHaveAttribute("d", firstLow ?? "");

  before = await mark(agent, trackId);
  at = await centre("Damping point");
  await dragBy(page, at, -60, 0);
  const afterDrag = (from: number, dx: number, width: number): number =>
    Math.round(from - (100 * dx) / width);
  const { width } = await panel.plot();
  await expect.poll(() => value("damping")).toBe(afterDrag(50, -60, width));
  // The width of the graph is the whole range; the point stays on the curve.
  const expectOnCurve = async (): Promise<void> => {
    const settings = { size: await value("size"), damping: await value("damping") };
    const box = await panel.plot();
    const ms = decayMs(settings, HIGH_HZ, RATE, -30);
    await expectAt(
      panel,
      "Damping point",
      box.x + ms / (await panel.msPerPx()),
      box.y + (30 / 72) * box.height,
    );
  };
  await expectOnCurve();
  expect(await high.getAttribute("d")).not.toBe(firstHigh);
  await expectDrawn();
  await screenshot(page, "reverb-damping-drag.png");
  await page.mouse.up();
  await expectOneStep(agent, before);
  expect(await value("size")).toBe(50);

  // The same way at every size: the damping hardly moves the curve of a small reverb.
  for (const reverbSize of [0, 100]) {
    await set(agent, deviceId, { size: reverbSize, damping: 50 });
    await expect(panel.point("Size point")).toHaveAttribute("aria-valuenow", String(reverbSize));
    await expect(panel.point("Damping point")).toHaveAttribute("aria-valuenow", "50");
    await dragBy(page, await centre("Damping point"), 30, 0);
    await page.mouse.up();
    await expect.poll(() => value("damping")).toBe(afterDrag(50, 30, width));
    await expectOnCurve();
  }

  // The longest reverb, still on the graph.
  await set(agent, deviceId, { size: 100, damping: 0 });
  await expect(caption).toContainText(/low 1\d(\.\d)? s/);
  await expectDrawn();
});

test("T-165 AC2 dragging the chorus point changes rate and depth in one undo step, and the wave is the engine's", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent, "chorus");
  const { trackId, deviceId, device, value, centre, point } = panel;
  const left = device.getByTestId(`chorus-left-${deviceId}`);
  const right = device.getByTestId(`chorus-right-${deviceId}`);
  const read = async () => [await value("rate"), await value("depth")];
  const expectDrawn = async (): Promise<void> => {
    const places = [0.07, 0.21, 0.4, 0.83];
    for (const curve of [left, right]) {
      await expect
        .poll(async () => {
          const [rate = NaN, depth = NaN] = await read();
          const length = (await panel.msPerPx()) * (await panel.plot()).width;
          const drawn = await drawnValues(curve, places, [9, 21]);
          return Math.max(
            ...places.map((place, i) =>
              Math.abs((drawn[i] ?? NaN) - chorusDelayMs({ rate, depth }, place * length, curve === right)),
            ),
          );
        })
        .toBeLessThan(0.25);
    }
  };
  const start = await read();
  await expectDrawn();
  const before = await mark(agent, trackId);
  const first = await left.getAttribute("d");
  const at = await centre("Point");
  await dragBy(page, at, 40, -35);
  await expect.poll(() => value("rate")).toBeLessThan(0.65);
  await expect.poll(() => value("depth")).toBeGreaterThan(5);
  await expectDrawn();
  await expectAt(panel, "Point", at.x + 40, at.y - 35);
  expect(await newestStep(agent)).toBe(before);
  await screenshot(page, "chorus-drag.png");
  await page.mouse.up();
  await expectOneStep(agent, before, true);
  expect(await read()).toEqual(start);
  await expect(left).toHaveAttribute("d", first ?? "");

  // The limits of both values can be reached.
  await dragBy(page, await centre("Point"), -500, -300);
  await page.mouse.up();
  await expect.poll(read).toEqual([5, 10]);
  await expectDrawn();
  await set(agent, deviceId, { rate: 0.1 });
  await expect(point("Point")).toHaveAttribute("aria-valuenow", "0.1");
  await dragBy(page, await centre("Point"), 700, 400);
  await page.mouse.up();
  await expect.poll(read).toEqual([0.05, 0]);
  await expectDrawn();

  // Right is slower, as in the drawing; the wheel up is faster, and moves also the smallest rate.
  await point("Point").focus();
  await page.keyboard.press("ArrowLeft");
  await expect.poll(() => value("rate")).toBe(0.06);
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => value("rate")).toBe(0.05);
  await page.keyboard.press("ArrowUp");
  await expect.poll(() => value("depth")).toBe(0.1);
  await point("Point").hover();
  await page.mouse.wheel(0, -100);
  await expect.poll(() => value("rate")).toBe(0.06);
});

test("T-165 the graphs follow an agent and undo, and are grey in a bypassed device", async ({
  page,
  agent,
}) => {
  for (const [pluginId, parameterId, curveId, changed] of [
    ["delay", "time", "delay-repeats", 700],
    ["reverb", "damping", "reverb-high", 100],
    ["chorus", "depth", "chorus-left", 9],
  ] as const) {
    await agent.call("project.new", {});
    const { deviceId, device } = await openPanel(page, agent, pluginId);
    const curve = device.getByTestId(`${curveId}-${deviceId}`);
    const start = (await curve.getAttribute("d")) ?? "";
    await set(agent, deviceId, { [parameterId]: changed });
    await expect(curve).not.toHaveAttribute("d", start);
    await agent.call("edit.undo", {});
    await expect(curve).toHaveAttribute("d", start);

    await agent.call("device.setBypass", { deviceId, bypassed: true });
    await expect(device).toHaveAttribute("data-bypassed", "true");
    await expect(device.locator(".graph-curve").last()).toHaveCSS("filter", "grayscale(1)");
  }
});
