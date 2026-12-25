// T-167: the panel of the synth. AC1 a drag of every envelope point, live and one undo step; AC2 the oscillator
// drawings against the formula that is tested on the engine (test/synthPanel.test.ts), for every waveform and mix. Also the
// filter curve, every parameter within reach at 1280 px, very short and long times, keys, agent, undo and presets.
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { drawnLevel, stageEnds, stageWidth } from "../src/panels/envelopeShape";
import {
  envelopeCutoff,
  mixValue,
  type OscillatorSettings,
  oscillatorValue,
  shownWaves,
  synthFilterDb,
} from "../src/panels/synth/synthSound";
import { expect, openUi, test } from "./fixtures";
import { drawnValues, expectOneStep, mark, newestStep, picture, RATE, set } from "./panelHelpers";

const reportDir = resolve(dirname(fileURLToPath(import.meta.url)), "../../docs/reports/T-167");

async function screenshot(page: Page, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, name) });
}

/** A MIDI track with the synth, selected in the UI. */
async function openPanel(page: Page, agent: EngineClient) {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Lead" });
  const { device: added } = await agent.call("device.addInstrument", {
    trackId: track.id,
    pluginId: "synth",
  });
  const deviceId = added.id;
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const device = page.getByTestId(`device-${deviceId}`);
  await expect(device.locator(".graph-plot")).toHaveCount(3);
  const point = (name: string): Locator =>
    device.getByRole("slider", { name: `Synth ${name} point`, exact: true });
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
  const plot = async (name: string) => {
    const box = await device
      .getByRole("group", { name: `Synth ${name}`, exact: true })
      .locator(".graph-plot")
      .boundingBox();
    if (box === null) throw new Error("no graph");
    return box;
  };
  const curve = (id: string): Locator => device.getByTestId(`synth-${id.replace("*", deviceId)}`);
  return { trackId: track.id, deviceId, device, point, centre, value, plot, curve };
}

type Panel = Awaited<ReturnType<typeof openPanel>>;

/** Presses at `from`, moves by (dx, dy) and keeps the button down. */
async function dragBy(page: Page, from: { x: number; y: number }, dx: number, dy: number): Promise<void> {
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(from.x + dx, from.y + dy, { steps: 8 });
}

const expectAt = (panel: Panel, name: string, x: number, y: number) =>
  expect
    .poll(async () => {
      const at = await panel.centre(name);
      return Math.max(Math.abs(at.x - x), Math.abs(at.y - y));
    })
    .toBeLessThan(1.5);

/** An envelope is drawn as the formula says, for the engine's values. */
async function expectEnvelope(panel: Panel, id: "ampEnv" | "filterEnv"): Promise<void> {
  await expect
    .poll(async () => {
      const envelope = {
        attack: await panel.value(`${id}Attack`),
        decay: await panel.value(`${id}Decay`),
        sustain: (await panel.value(`${id}Sustain`)) / 100,
        release: await panel.value(`${id}Release`),
      };
      const { attackEnd, decayEnd, holdEnd, releaseEnd } = stageEnds(envelope);
      const places = [
        attackEnd / 2,
        (attackEnd + decayEnd) / 2,
        (decayEnd + holdEnd) / 2,
        (holdEnd + releaseEnd) / 2,
      ];
      const drawn = await drawnValues(
        panel.curve(`envelope-*-${id === "ampEnv" ? "0" : "1"}`),
        places,
        [0, 100],
      );
      return Math.max(
        ...places.map((place, i) => Math.abs((drawn[i] ?? NaN) - 100 * (drawnLevel(envelope, place) ?? NaN))),
      );
    }, id)
    .toBeLessThan(2.5);
}

test("T-167 AC1 dragging the envelope points changes attack, decay, sustain and release, one undo step each", async ({
  page,
  agent,
}) => {
  test.setTimeout(90_000);
  const panel = await openPanel(page, agent);
  const { trackId, device, value, centre, curve } = panel;
  await set(agent, panel.deviceId, { filterEnvSustain: 40 });
  await expectEnvelope(panel, "ampEnv");
  await expectEnvelope(panel, "filterEnv");

  for (const [envelope, id, index] of [
    ["Amp", "ampEnv", "0"],
    ["Filter", "filterEnv", "1"],
  ] as const) {
    await device.getByRole("button", { name: `Synth ${envelope} envelope points` }).click();
    const path = curve(`envelope-*-${index}`);
    const all = async () =>
      Object.fromEntries(
        await Promise.all(
          ["Attack", "Decay", "Sustain", "Release"].map(
            async (stage) => [stage, await value(id + stage)] as const,
          ),
        ),
      );
    const start = await all();
    const { width, height } = await panel.plot("envelopes");
    for (const [name, dx, dy, changes] of [
      ["attack", 24, 5, ["Attack"]],
      ["decay and sustain", 18, 0, ["Decay"]],
      ["sustain", 6, -14, ["Sustain"]],
      ["release", 20, -9, ["Release"]],
      ["decay and sustain", -15, 12, ["Decay", "Sustain"]],
    ] as const) {
      const what = `${envelope} ${name}`;
      const before = await mark(agent, trackId);
      const first = (await path.getAttribute("d")) ?? "";
      const point = `${envelope} envelope ${name}`;
      const at = await centre(point);
      await dragBy(page, at, dx, dy);
      await expectAt(
        panel,
        point,
        at.x + (name === "sustain" ? 0 : dx),
        at.y + (name === "attack" || name === "release" ? 0 : dy),
      );
      // Live, in the engine and in the drawing, and by as much as the scale of the graph says.
      for (const stage of changes) {
        const from = start[stage] ?? NaN;
        const moved = async (): Promise<number> => {
          const now = await value(id + stage);
          return stage === "Sustain"
            ? ((from - now) / 100) * height - dy
            : (stageWidth(now) - stageWidth(from)) * width - dx;
        };
        await expect.poll(async () => Math.abs(await moved()), `${what}: ${stage}`).toBeLessThan(1.2);
      }
      await expectEnvelope(panel, id);
      expect(await path.getAttribute("d")).not.toBe(first);
      expect(await newestStep(agent)).toBe(before);
      if (changes.length === 2) await screenshot(page, `envelope-drag-${envelope.toLowerCase()}.png`);
      await page.mouse.up();
      const after = await all();
      for (const stage of Object.keys(start))
        if (!(changes as readonly string[]).includes(stage))
          expect(after[stage], `${what} leaves ${stage}`).toBe(start[stage]);
      await expectOneStep(agent, before, true);
      expect(await all(), what).toEqual(start);
      await expect(path).toHaveAttribute("d", first);
    }
  }
});

test("T-167 envelopes from 1 ms to 10 s stay in the graph, and their points can be dragged and used by keyboard", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent);
  const { deviceId, device, value, centre, point, trackId } = panel;
  const box = await panel.plot("envelopes");
  await set(agent, deviceId, { ampEnvAttack: 10000, ampEnvDecay: 10000, ampEnvRelease: 10000 });
  await expectAt(panel, "Amp envelope release", box.x + box.width, box.y + box.height);
  await expectEnvelope(panel, "ampEnv");
  await screenshot(page, "envelope-longest.png");

  // To the shortest times with one drag each, and back up.
  for (const [name, id] of [
    ["attack", "ampEnvAttack"],
    ["decay and sustain", "ampEnvDecay"],
    ["release", "ampEnvRelease"],
  ] as const) {
    await dragBy(page, await centre(`Amp envelope ${name}`), -box.width / 2, 0);
    await page.mouse.up();
    await expect.poll(() => value(id), name).toBe(1);
  }
  await expect(point("Amp envelope release")).toHaveAttribute("aria-valuetext", "Release 1.0 ms");
  await expectEnvelope(panel, "ampEnv");
  await screenshot(page, "envelope-shortest.png");
  // The attack's point is still there to be dragged, and a pixel is a small step for such a time.
  await dragBy(page, await centre("Amp envelope attack"), 4, 0);
  await page.mouse.up();
  await expect.poll(() => value("ampEnvAttack")).toBeGreaterThan(2);
  expect(await value("ampEnvAttack")).toBeLessThan(8);
  expect(await value("ampEnvDecay")).toBe(1);

  // Keys: a single value is a slider, D has one value per direction. Each press is one undo step.
  await point("Amp envelope attack").focus();
  await page.keyboard.press("End");
  await expect.poll(() => value("ampEnvAttack")).toBe(10000);
  await page.keyboard.press("Home");
  await expect.poll(() => value("ampEnvAttack")).toBe(1);
  let before = await mark(agent, trackId);
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => value("ampEnvAttack")).toBe(1.1);
  await expectOneStep(agent, before);
  await page.keyboard.press("Tab");
  await expect(point("Amp envelope decay and sustain")).toBeFocused();
  await page.keyboard.press("ArrowUp");
  await expect.poll(() => value("ampEnvSustain")).toBe(71);
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => value("ampEnvDecay")).toBe(1.1);
  before = await mark(agent, trackId);
  await page.keyboard.press("Delete");
  await expect.poll(() => value("ampEnvDecay")).toBe(250);
  expect(await value("ampEnvSustain")).toBe(70);
  await expectOneStep(agent, before);

  // A number selects its envelope; the points then are those of the other one.
  await device.getByRole("slider", { name: "Synth Filter Env Release", exact: true }).focus();
  await expect(point("Filter envelope release")).toBeVisible();
  await expect(point("Amp envelope release")).toHaveCount(0);
  await expect(device.getByRole("button", { name: "Synth Filter envelope points" })).toHaveAttribute(
    "aria-pressed",
    "true",
  );
});

test("T-167 AC2 the oscillator drawings follow waveform, octave, detune and mix", async ({ page, agent }) => {
  const panel = await openPanel(page, agent);
  const { deviceId, device, value, curve } = panel;
  const oscillator = async (id: string): Promise<OscillatorSettings> => ({
    waveform: await value(`${id}Waveform`),
    octave: await value(`${id}Octave`),
    detune: await value(`${id}Detune`),
    level: (await value(`${id}Level`)) / 100,
  });
  const places = Array.from({ length: 37 }, (_, i) => 0.013 + i * 0.0263);
  /** Both waves and their sum, read from the screen. `top` is the end of the scale. */
  const expectDrawn = async (what: string, top: number): Promise<void> => {
    const both = [await oscillator("osc1"), await oscillator("osc2")];
    const waves = shownWaves(both);
    const range = [-top * 1.05, top * 1.05] as const;
    for (const [id, at] of [
      ["osc1", (x: number) => oscillatorValue(both[0] as OscillatorSettings, x)],
      ["osc2", (x: number) => oscillatorValue(both[1] as OscillatorSettings, x)],
      ["mix", (x: number) => mixValue(both, x)],
    ] as const) {
      const path = curve(`${id}-*`);
      if (id !== "mix" && both[id === "osc1" ? 0 : 1]?.level === 0) {
        await expect(path, `${what}: ${id} is off`).toHaveAttribute("d", "");
        continue;
      }
      // Not at the steps, which are one or two pixels wide.
      const steady = places.filter(
        (place) => Math.abs(at((place + 0.01) * waves) - at((place - 0.01) * waves)) < 0.4 * top,
      );
      expect(steady.length).toBeGreaterThan(10);
      await expect
        .poll(async () => {
          const drawn = await drawnValues(path, steady, range);
          return Math.max(...steady.map((place, i) => Math.abs((drawn[i] ?? NaN) - at(place * waves)) / top));
        }, `${what}: ${id}`)
        .toBeLessThan(0.06);
    }
  };
  await expectDrawn("default", 1);

  // Chosen in the panel.
  const pictures = new Set<string | null>();
  for (const waveform of ["Sine", "Triangle", "Saw", "Square"]) {
    await device.getByRole("combobox", { name: "Synth Osc 1 Waveform" }).selectOption(waveform);
    await expect
      .poll(async () => ["Sine", "Triangle", "Saw", "Square"][await value("osc1Waveform")])
      .toBe(waveform);
    await expectDrawn(waveform, 1);
    pictures.add(await curve("osc1-*").getAttribute("d"));
    pictures.add(await curve("mix-*").getAttribute("d"));
  }
  expect(pictures.size).toBe(8);

  // The mix, by dragging the number of a level.
  const level = await device.getByRole("slider", { name: "Synth Osc 2 Level", exact: true }).boundingBox();
  if (level === null) throw new Error("no level");
  const before = await curve("mix-*").getAttribute("d");
  await dragBy(page, { x: level.x + level.width / 2, y: level.y + level.height / 2 }, 14, 0);
  await expect.poll(() => value("osc2Level")).toBeGreaterThan(60);
  await expect(curve("mix-*")).not.toHaveAttribute("d", before ?? "");
  await page.mouse.up();
  await expectDrawn("osc 2 louder", 2);

  // By an agent: pitch, and an oscillator that is off.
  await set(agent, deviceId, { osc1Octave: 1, osc2Waveform: 1, osc2Detune: 60 });
  await expectDrawn("octave and detune", 2);
  await screenshot(page, "oscillators.png");
  await set(agent, deviceId, { osc2Octave: -3 });
  await expectDrawn("three octaves down", 2);
  await set(agent, deviceId, { osc1Level: 0, osc2Level: 50 });
  await expectDrawn("only osc 2", 1);

  // Noise: a band of its level around the mix.
  await expect(curve("noise-*")).toHaveCount(0);
  await set(agent, deviceId, { osc2Level: 0, noiseLevel: 60 });
  const band = await panel.plot("oscillators");
  await expect
    .poll(async () => ((await curve("noise-*").boundingBox())?.height ?? 0) / band.height)
    .toBeCloseTo(0.6 / 1.05, 1);
});

test("T-167 the filter curve is the engine's, and its points move cutoff, resonance and envelope amount", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent);
  const { trackId, deviceId, value, centre, curve, point } = panel;
  const places = [0.1, 0.3, 0.45, 0.6, 0.7];
  const expectDrawn = async (id: "filter" | "filter-peak"): Promise<void> => {
    await expect
      .poll(async () => {
        const amount = id === "filter" ? 0 : await value("filterEnvAmount");
        const settings = {
          kind: (["lowPass", "highPass", "bandPass"] as const)[await value("filterType")] ?? "lowPass",
          cutoff: envelopeCutoff(await value("filterCutoff"), amount),
          resonance: await value("filterResonance"),
        };
        const drawn = await drawnValues(curve(`${id}-*`), places, [-32, 24]);
        return Math.max(
          ...places.map((place, i) => {
            const db = synthFilterDb(settings, RATE, 20 * 1000 ** place) ?? NaN;
            return db < -45 ? 0 : Math.abs((drawn[i] ?? NaN) - db);
          }),
        );
      }, id)
      .toBeLessThan(0.7);
  };
  await expectDrawn("filter");
  await expect(curve("filter-peak-*")).toHaveCount(0);

  let before = await mark(agent, trackId);
  let at = await centre("Filter");
  await dragBy(page, at, -30, -20);
  await expect.poll(() => value("filterCutoff")).toBeLessThan(1500);
  await expect.poll(() => value("filterResonance")).toBeGreaterThan(2);
  await expectAt(panel, "Filter", at.x - 30, at.y - 20);
  await page.mouse.up();
  await expectOneStep(agent, before);
  await expectDrawn("filter");

  before = await mark(agent, trackId);
  at = await centre("Filter envelope amount");
  await dragBy(page, at, 40, 0);
  await expect.poll(() => value("filterEnvAmount")).toBeGreaterThan(1);
  await expectAt(panel, "Filter envelope amount", at.x + 40, at.y);
  await page.mouse.up();
  await expectOneStep(agent, before);
  await expectDrawn("filter-peak");
  await screenshot(page, "filter-envelope-amount.png");

  // The top of a band-pass stays at 0 dB, and its point too, while the resonance changes.
  for (const type of [1, 2]) {
    await set(agent, deviceId, { filterType: type });
    await expectDrawn("filter");
    await expectDrawn("filter-peak");
  }
  at = await centre("Filter");
  const resonance = await value("filterResonance");
  await dragBy(page, at, 0, -10);
  await page.mouse.up();
  await expect.poll(() => value("filterResonance")).toBeGreaterThan(resonance);
  await expectAt(panel, "Filter", at.x, at.y);
  await expectDrawn("filter");
  await point("Filter envelope amount").focus();
  await page.keyboard.press("Home");
  await expect.poll(() => value("filterEnvAmount")).toBe(-8);
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => value("filterEnvAmount")).toBe(-7.75);
});

test("T-167 every parameter has its control in the panel, all in view at 1280 px", async ({
  page,
  agent,
}) => {
  const { deviceId, device } = await openPanel(page, agent);
  const { parameters } = await agent.call("device.listParameters", { deviceId });
  expect(parameters).toHaveLength(22);
  const list = page.locator(".device-list");
  const view = await list.boundingBox();
  if (view === null) throw new Error("no device list");
  const inside = async (locator: Locator, name: string): Promise<void> => {
    const box = await locator.boundingBox();
    if (box === null) throw new Error(`${name} is not visible`);
    expect(box.x, name).toBeGreaterThanOrEqual(view.x);
    expect(box.x + box.width, name).toBeLessThanOrEqual(view.x + view.width);
    expect(box.y, name).toBeGreaterThanOrEqual(view.y);
    expect(box.y + box.height, name).toBeLessThanOrEqual(view.y + view.height);
  };
  await inside(device, "the device");
  for (const { id, name } of parameters) {
    const control = device.getByTestId(`parameter-${deviceId}-${id}`);
    await expect(control, name).toHaveAttribute("aria-label", `Synth ${name}`);
    await inside(control, name);
  }
  await expect(device.locator(".device-parameter")).toHaveCount(0); // nothing left for the generic list
  expect(await list.evaluate((element) => element.scrollWidth - element.clientWidth)).toBe(0);
  const parametersBox = device.getByRole("group", { name: "Synth parameters" });
  expect(await parametersBox.evaluate((element) => element.scrollHeight - element.clientHeight)).toBe(0);

  // The longest texts are not cut.
  await set(agent, deviceId, {
    level: -59.9,
    osc1Waveform: 1,
    osc1Octave: -3,
    osc1Detune: -99.9,
    osc1Level: 100,
    osc2Octave: -3,
    osc2Detune: -99.9,
    osc2Level: 100,
    noiseLevel: 100,
    filterCutoff: 19999.9,
    filterResonance: 9.999,
    filterEnvAmount: -7.75,
    ampEnvAttack: 9999.9,
    ampEnvDecay: 9999.9,
    ampEnvSustain: 100,
    ampEnvRelease: 9999.9,
    filterEnvAttack: 9999.9,
  });
  await expect(device.getByTestId(`parameter-${deviceId}-filterEnvAttack`)).toHaveText("10000");
  const expectWhole = async (): Promise<void> => {
    const cut = await device
      .locator(".value-number")
      .evaluateAll((numbers) =>
        numbers
          .filter((number) => number.scrollWidth > number.clientWidth)
          .map((number) => number.textContent),
      );
    expect(cut).toEqual([]);
  };
  await expectWhole();
  await screenshot(page, "longest-texts.png");

  // The limits, and a level between two whole percents, as a drag gives it.
  await set(agent, deviceId, { osc1Detune: -100, filterCutoff: 20000, filterResonance: 10, level: -60 });
  await set(agent, deviceId, {
    ampEnvAttack: 10000,
    ampEnvDecay: 999.9,
    osc1Level: 81.17647,
    filterEnvAmount: -8,
  });
  const level = device.getByTestId(`parameter-${deviceId}-osc1Level`);
  await expect(level).toHaveText("81.2");
  await expect(level).toHaveAttribute("aria-valuetext", /^81\.17\d* %$/);
  await expect(device.getByTestId(`parameter-${deviceId}-filterEnvAmount`)).toHaveText(/^-8/);
  await expectWhole();

  // A number without its unit is spoken with it, and can be typed.
  const release = device.getByTestId(`parameter-${deviceId}-ampEnvRelease`);
  await expect(release).toHaveAttribute("aria-valuetext", "9999.9 ms");
  await release.focus();
  await page.keyboard.press("Enter");
  await page.keyboard.press("Control+a");
  await page.keyboard.type("320");
  await page.keyboard.press("Enter");
  await expect(release).toHaveAttribute("aria-valuetext", "320.0 ms");
});

test("T-167 the drawings follow an agent, undo and a preset, are grey when bypassed, and show the live spectrum", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent);
  const { trackId, deviceId, device, curve } = panel;
  const drawings = ["osc1-*", "osc2-*", "mix-*", "filter-*", "envelope-*-0", "envelope-*-1"].map(curve);
  const paths = () => Promise.all(drawings.map((path) => path.getAttribute("d")));
  const start = await paths();
  await screenshot(page, "default.png");

  await device.getByRole("combobox", { name: "Synth preset" }).selectOption({ label: "Pluck" });
  await expect.poll(async () => (await paths()).filter((path, i) => path === start[i])).toEqual([]);
  await expectEnvelope(panel, "ampEnv");
  await expectEnvelope(panel, "filterEnv");
  await agent.call("edit.undo", {});
  await expect.poll(paths).toEqual(start);
  await set(agent, deviceId, { filterEnvDecay: 4000 });
  await expect(curve("envelope-*-1")).not.toHaveAttribute("d", start[5] ?? "");
  await expectEnvelope(panel, "filterEnv");
  await agent.call("edit.undo", {});
  await expect.poll(paths).toEqual(start);

  const { clip } = await agent.call("clip.createMidi", { trackId, start: 0, length: 8 });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [{ pitch: 48, start: 0, length: 8, velocity: 100 }],
  });
  await agent.call("transport.play", {});
  const spectrum = device.getByTestId(`spectrum-${deviceId}`);
  await expect.poll(async () => (await picture(spectrum)).painted).toBeGreaterThan(500);
  await screenshot(page, "playing.png");
  await agent.call("transport.stop", {});

  await agent.call("device.setBypass", { deviceId, bypassed: true });
  await expect(device).toHaveAttribute("data-bypassed", "true");
  for (const graph of await device.locator(".graph-curve").all())
    await expect(graph).toHaveCSS("filter", "grayscale(1)");
});
