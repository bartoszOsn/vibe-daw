// T-161 parameter controls by type: dropdowns and switches, typed values, default on double-click and fine Shift
// drags, for built-in and VST3 devices (AC1, AC2) and for faders, pans and sends in the track headers and the
// mixer view (AC3). Every result is checked in the engine. Screenshots for the report.
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { DeviceParameter } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-161");

async function screenshot(page: Page, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, name) });
}

/** The folder of VibeTestTypes in the build the engine binary belongs to (single-config Debug build). */
function testPluginsDir(): string {
  const fromEnv = process.env["VIBE_TEST_TYPES_PLUGINS_DIR"];
  if (fromEnv !== undefined) return fromEnv;
  const bin = resolve(repoRoot, process.env["VIBE_ENGINE_BIN"] ?? "build/linux-debug/bin/vibe-engine");
  return resolve(dirname(dirname(bin)), "test-plugins-types", "Debug", "VST3");
}

/** VibeTestTypes: one parameter of every type; its Cutoff is shown in Hz and kHz and has no plain value. */
async function typesPlugin(agent: EngineClient): Promise<string> {
  await agent.call("plugins.scan", { paths: [testPluginsDir()] }, { timeoutMs: 60_000 });
  const plugin = (await agent.call("plugins.list", {})).plugins.find(({ name }) => name === "VibeTestTypes");
  if (plugin === undefined) throw new Error("VibeTestTypes was not scanned");
  return plugin.id;
}

/** An audio track with one effect, its device panel open. */
async function effectPanel(page: Page, agent: EngineClient, pluginId: string) {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const panel = page.getByRole("group", { name: `${device.name} parameters` });
  await expect(panel).toBeVisible();
  const parameter = async (name: string): Promise<DeviceParameter> => {
    const { parameters } = await agent.call("device.listParameters", { deviceId: device.id });
    const found = parameters.find((candidate) => candidate.name === name);
    if (found === undefined) throw new Error(`${name} not found`);
    return found;
  };
  return { deviceId: device.id, name: device.name, panel, parameter };
}

const undoStep = async (agent: EngineClient) => (await agent.call("edit.getHistory", {})).undoDescription;
const numberOf = (slider: Locator): Locator => slider.locator(".value-number");
const field = (page: Page, label: string) => page.getByRole("textbox", { name: `${label} value` });
const refusal = (page: Page) => page.getByRole("alert");

async function centre(locator: Locator): Promise<{ x: number; y: number; width: number }> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("control not visible");
  return { x: box.x + box.width / 2, y: box.y + box.height / 2, width: box.width };
}

test("T-161 AC1 the filter mode is a dropdown; choosing, undo, agent changes and Delete match the engine", async ({
  page,
  agent,
}) => {
  const { deviceId, panel, parameter } = await effectPanel(page, agent, "filter");
  const mode = panel.getByRole("combobox", { name: "Filter Mode" });
  await expect(mode.getByRole("option")).toHaveText(["Low-pass", "High-pass"]);
  await expect(mode).toHaveValue("0");
  await expect(panel.getByRole("slider", { name: "Filter Mode" })).toHaveCount(0);

  await mode.selectOption({ label: "High-pass" });
  await expect.poll(async () => (await parameter("Mode")).text).toBe("High-pass");
  await agent.call("edit.undo", {}); // one step
  expect((await parameter("Mode")).text).toBe("Low-pass");
  await expect(mode).toHaveValue("0");

  await agent.call("device.setParameter", { deviceId, parameterId: "mode", text: "High-pass" });
  await expect(mode).toHaveValue("1");
  await mode.focus();
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await parameter("Mode")).text).toBe("Low-pass");
  await expect(mode).toHaveValue("0");
  // Double-clicking the name restores the default of every kind of control.
  await agent.call("device.setParameter", { deviceId, parameterId: "mode", text: "High-pass" });
  await expect(mode).toHaveValue("1");
  await panel.getByText("Mode", { exact: true }).dblclick();
  await expect.poll(async () => (await parameter("Mode")).text).toBe("Low-pass");
});

test("T-161 AC1 a VST3 on/off parameter is a switch and a VST3 choice a dropdown", async ({
  page,
  agent,
}) => {
  const { panel, parameter } = await effectPanel(page, agent, await typesPlugin(agent));
  const drive = panel.getByRole("switch", { name: "VibeTestTypes Drive" });
  const start = await parameter("Drive");
  expect(start.type).toBe("toggle");
  await expect(drive).toBeChecked();
  await expect(drive).toHaveText(start.text);
  await drive.click();
  await expect.poll(async () => (await parameter("Drive")).normalized).toBe(0);
  await expect(drive).not.toBeChecked();
  await expect(drive).toHaveText((await parameter("Drive")).text);
  await screenshot(page, "vst3-types.png");
  await agent.call("edit.undo", {});
  expect((await parameter("Drive")).normalized).toBe(1);
  await expect(drive).toBeChecked();
  await drive.focus();
  await page.keyboard.press("Enter"); // like every button; Space stays play/pause
  await expect.poll(async () => (await parameter("Drive")).normalized).toBe(0);
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await parameter("Drive")).normalized).toBe(1);

  const mode = panel.getByRole("combobox", { name: "VibeTestTypes Mode" });
  await expect(mode).toHaveValue("1");
  await mode.selectOption({ label: "Band-pass" });
  await expect.poll(async () => (await parameter("Mode")).text).toBe("Band-pass");
});

test("T-161 AC2 a typed value with a unit or a decimal comma is set as one undo step", async ({
  page,
  agent,
}) => {
  const { panel, parameter } = await effectPanel(page, agent, "filter");
  const slider = panel.getByRole("slider", { name: "Filter Cutoff" });
  const input = field(page, "Filter Cutoff");
  const cutoff = async () => (await parameter("Cutoff")).value;
  const start = await parameter("Cutoff");

  await numberOf(slider).click();
  await expect(input).toBeFocused();
  await expect(input).toHaveValue(start.text);
  await page.keyboard.type("1.2 kHz"); // the old text is selected
  await page.keyboard.press("Enter");
  await expect.poll(cutoff).toBe(1200);
  await expect(input).toHaveCount(0);
  await expect(slider).toBeFocused();
  await expect(slider).toHaveText((await parameter("Cutoff")).text);
  await agent.call("edit.undo", {});
  expect(await cutoff()).toBe(start.value);
  await expect(slider).toHaveText(start.text);

  // Enter opens the field from the keyboard; a decimal comma works; no unit means the parameter's own.
  await page.keyboard.press("Enter");
  await expect(input).toBeFocused();
  await page.keyboard.type("2,5 kHz");
  await page.keyboard.press("Enter");
  await expect.poll(cutoff).toBe(2500);
  await numberOf(slider).click();
  await page.keyboard.type("440");
  await panel.getByText("Mode", { exact: true }).click(); // leaving the field applies it, like the tempo
  await expect.poll(cutoff).toBe(440);
  await expect(input).toHaveCount(0);
});

test("T-161 AC2 Escape cancels, a refused text says why and stays, an unedited field changes nothing", async ({
  page,
  agent,
}) => {
  const { deviceId, panel, parameter } = await effectPanel(page, agent, "filter");
  const slider = panel.getByRole("slider", { name: "Filter Cutoff" });
  const input = field(page, "Filter Cutoff");
  const cutoff = async () => (await parameter("Cutoff")).value;
  await agent.call("device.setParameter", { deviceId, parameterId: "cutoff", value: 1234.56 });
  await expect(slider).toHaveText((await parameter("Cutoff")).text);
  const before = await cutoff();
  const step = await undoStep(agent);

  await numberOf(slider).click();
  await page.keyboard.type("300");
  await page.keyboard.press("Escape");
  await expect(input).toHaveCount(0);
  await expect(slider).toBeFocused();

  // The shown text is rounded; Enter on it must not set the rounded value.
  await numberOf(slider).click();
  await page.keyboard.press("Enter");
  await expect(input).toHaveCount(0);

  await numberOf(slider).click();
  await page.keyboard.type("99 kHz");
  await page.keyboard.press("Enter");
  await expect(refusal(page)).toHaveText(
    /^Cutoff cannot be set to “99 kHz”\. Type a number from \d+ to \d+ Hz\.$/,
  );
  await expect(input).toBeFocused();
  await expect(input).toHaveAttribute("aria-invalid", "true");
  await screenshot(page, "typed-refused.png");
  await page.keyboard.type("loud");
  await expect(refusal(page)).toHaveCount(0);
  await page.keyboard.press("Enter");
  await expect(refusal(page)).toContainText("“loud”");
  expect(await cutoff()).toBe(before);
  expect(await undoStep(agent)).toBe(step);
  await page.keyboard.press("Escape");
  await expect(refusal(page)).toHaveCount(0);

  // Left with a refused text: the field closes and the reason goes to the status bar.
  await numberOf(slider).click();
  await page.keyboard.type("loud");
  await panel.getByText("Mode", { exact: true }).click();
  await expect(input).toHaveCount(0);
  await expect(page.locator(".statusbar-error")).toContainText("Cutoff cannot be set to “loud”");
  expect(await cutoff()).toBe(before);
});

test("T-161 AC2 a VST3 frequency without a plain value takes typed values too", async ({ page, agent }) => {
  const { panel, parameter } = await effectPanel(page, agent, await typesPlugin(agent));
  const slider = panel.getByRole("slider", { name: "VibeTestTypes Cutoff" });
  const start = await parameter("Cutoff");
  expect(start.type).toBe("frequency");
  expect(start.value).toBeUndefined();
  await numberOf(slider).click();
  await page.keyboard.type("1,2 kHz");
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await parameter("Cutoff")).text).toBe("1.20 kHz");
  await expect(slider).toHaveText("1.20 kHz");
  await numberOf(slider).dblclick();
  await expect.poll(async () => (await parameter("Cutoff")).text).toBe(start.text);
});

test("T-161 AC2 a double-click restores the default in one step, on the number and beside it, fast or slow", async ({
  page,
  agent,
}) => {
  const { deviceId, panel, parameter } = await effectPanel(page, agent, "filter");
  const slider = panel.getByRole("slider", { name: "Filter Cutoff" });
  const start = await parameter("Cutoff");
  const { x, y, width } = await centre(slider);
  for (const [at, delay] of [
    [x, 0],
    [x, 300],
    [x - width / 2 + 4, 0],
  ] as const) {
    const { parameter: moved } = await agent.call("device.setParameter", {
      deviceId,
      parameterId: "cutoff",
      value: 300,
    });
    await expect(slider).toHaveText(moved.text);
    await page.mouse.move(at, y);
    await page.mouse.down({ clickCount: 1 });
    await page.mouse.up({ clickCount: 1 });
    await page.waitForTimeout(delay);
    await page.mouse.down({ clickCount: 2 });
    await page.mouse.up({ clickCount: 2 });
    await expect.poll(async () => (await parameter("Cutoff")).value).toBe(start.defaultValue);
    await expect(field(page, "Filter Cutoff")).toHaveCount(0);
    await expect(slider).toHaveText(start.text);
    await agent.call("edit.undo", {});
    expect((await parameter("Cutoff")).value).toBe(300);
  }
  // Once the field is open, a double-click in it selects a word as usual.
  await numberOf(slider).click();
  await expect(field(page, "Filter Cutoff")).toBeFocused();
  await field(page, "Filter Cutoff").click();
  await field(page, "Filter Cutoff").dblclick();
  await expect(field(page, "Filter Cutoff")).toBeFocused();
  expect((await parameter("Cutoff")).value).toBe(300);
});

test("T-161 AC2 Shift makes a drag finer, also mid-drag without a jump, live and as one undo step", async ({
  page,
  agent,
}) => {
  const { panel, parameter } = await effectPanel(page, agent, "reverb");
  const slider = panel.getByRole("slider", { name: "Reverb Size", exact: true });
  const size = async () => (await parameter("Size")).normalized;
  const start = await size();
  const undoBefore = await undoStep(agent);
  const { x, y, width } = await centre(slider);
  const expectSize = (expected: number) => expect.poll(size).toBeCloseTo(expected, 4);

  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x + 20, y, { steps: 4 });
  await expectSize(start + 20 / width); // live: the button is still down
  await expect(slider).toHaveText((await parameter("Size")).text); // the engine's text, not a position
  await page.keyboard.down("Shift");
  await page.mouse.move(x + 21, y); // 1 px with Shift: a tenth of a pixel, no jump
  await expectSize(start + 20.1 / width);
  await page.mouse.move(x + 40, y, { steps: 4 });
  await expectSize(start + 22 / width);
  await page.keyboard.up("Shift");
  await page.mouse.move(x + 41, y);
  await expectSize(start + 23 / width);
  expect(await undoStep(agent)).toBe(undoBefore);
  await page.mouse.up();
  await expect.poll(() => undoStep(agent)).toBe("device.setParameter");
  await agent.call("edit.undo", {});
  expect(await size()).toBe(start);
  expect(await undoStep(agent)).toBe(undoBefore);
  await expect(field(page, "Reverb Size")).toHaveCount(0); // a drag on the number does not open the field
});

test("T-161 changes from the engine show at once, also while a value is typed", async ({ page, agent }) => {
  const { deviceId, panel, parameter } = await effectPanel(page, agent, "filter");
  const slider = panel.getByRole("slider", { name: "Filter Cutoff" });
  await numberOf(slider).click();
  await page.keyboard.type("50");
  const { parameter: set } = await agent.call("device.setParameter", {
    deviceId,
    parameterId: "cutoff",
    value: 3000,
  });
  await expect(slider).toHaveAttribute("aria-valuetext", set.text);
  await expect(field(page, "Filter Cutoff")).toHaveValue("50"); // the typed text is kept
  await page.keyboard.press("Escape");
  await expect(slider).toHaveText(set.text);
  expect((await parameter("Cutoff")).value).toBe(3000);
});

/** The rules of T-161 on one mixer control; `read` gives the engine's value. */
async function checkMixerControl(
  page: Page,
  agent: EngineClient,
  {
    label,
    slider,
    number,
    read,
    typed,
    reset,
    refused,
    vertical,
  }: {
    label: string;
    slider: Locator;
    /** What is clicked to type. */
    number: Locator;
    read: () => Promise<number | null>;
    /** Text with a decimal comma and the value it means. */
    typed: [string, number];
    reset: number;
    refused: string;
    vertical: boolean;
  },
): Promise<void> {
  const input = field(page, label);
  await number.click();
  await expect(input).toBeFocused();
  await page.keyboard.type(typed[0]);
  await page.keyboard.press("Enter");
  await expect.poll(read).toBeCloseTo(typed[1], 6);
  await expect(input).toHaveCount(0);

  await number.click();
  await page.keyboard.type("nonsense");
  await page.keyboard.press("Enter");
  await expect(refusal(page)).toContainText(refused);
  await page.keyboard.press("Escape");
  await expect(refusal(page)).toHaveCount(0);
  expect(await read()).toBeCloseTo(typed[1], 6);

  // The same travel with Shift moves a tenth as far (compared as positions of the control).
  let loops = 0;
  const travel = async (shift: boolean): Promise<number> => {
    // A step with a name of its own below the drag's: the typed value before it has the same name as the drag.
    loops += 1;
    const mark = `before drag ${String(loops)} of ${label}`;
    const setLoop = { method: "transport.setLoop", params: { enabled: false, start: 0, length: 4 + loops } };
    await agent.call("edit.batch", { label: mark, commands: [setLoop] });
    const before = Number(await slider.getAttribute("aria-valuenow"));
    const { x, y } = await centre(slider);
    if (shift) await page.keyboard.down("Shift");
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(vertical ? x : x + 10, vertical ? y - 10 : y, { steps: 5 });
    await expect.poll(read).not.toBeCloseTo(before, 6); // live
    await page.mouse.up();
    if (shift) await page.keyboard.up("Shift");
    // The release and the agent's calls take different connections. An undo that overtakes the drag's last call undoes
    // the drag so far, and the last call then sets the value again, as for every undo by an agent during a drag.
    await expect.poll(() => undoStep(agent)).not.toBe(mark);
    const after = (await read()) ?? Number.NaN;
    await agent.call("edit.undo", {}); // one step
    expect(await read()).toBeCloseTo(before, 6);
    expect(await undoStep(agent)).toBe(mark);
    await expect(slider).toHaveAttribute("aria-valuenow", String(before));
    return after - before;
  };
  const coarse = await travel(false);
  const fine = await travel(true);
  expect(fine).toBeGreaterThan(0);
  expect(fine).toBeLessThan(coarse / 5);

  await number.dblclick();
  await expect.poll(read).toBe(reset);
  await expect(input).toHaveCount(0);
  // Nothing of this renamed or moved the track.
  await expect(page.getByRole("textbox", { name: /^Rename/ })).toHaveCount(0);
}

test("T-161 AC3 fader and pan in the track header follow the same rules", async ({ page, agent }) => {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bass" });
  await openUi(page);
  const state = async () => (await agent.call("project.get", {})).tracks[0];
  const fader = page.getByTestId(`track-volume-${track.id}`);
  await checkMixerControl(page, agent, {
    label: "Bass volume",
    slider: fader,
    number: numberOf(fader),
    read: async () => (await state())?.volumeDb ?? null,
    typed: ["-6,5 dB", -6.5],
    reset: 0,
    refused: "Type a level up to +6 dB",
    vertical: false,
  });
  const knob = page.getByTestId(`track-pan-${track.id}`);
  await checkMixerControl(page, agent, {
    label: "Bass pan",
    slider: knob,
    number: knob, // no room for a number in the header: a click on the knob opens the field
    read: async () => (await state())?.pan ?? null,
    typed: ["12,5L", -0.25],
    reset: 0,
    refused: "Type a pan from 50L to 50R",
    vertical: true,
  });
  await knob.click();
  await screenshot(page, "track-header-pan-field.png");
});

test("T-161 AC3 faders, pans and sends in the mixer view follow the same rules, also on the master", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bass" });
  const { track: bus } = await agent.call("track.create", { kind: "return", name: "Room" });
  await openUi(page);
  await page.getByRole("tab", { name: "Mixer" }).click();
  const mixer = page.getByRole("region", { name: "Mixer" });
  const project = () => agent.call("project.get", {});
  const bass = async () => (await project()).tracks.find(({ id }) => id === track.id);
  for (const [name, id, read] of [
    ["Bass", track.id, bass],
    ["Master", "master", async () => (await project()).master],
  ] as const) {
    const fader = mixer.getByTestId(`mixer-volume-${id}`);
    await checkMixerControl(page, agent, {
      label: `${name} volume`,
      slider: fader,
      number: numberOf(fader),
      read: async () => (await read())?.volumeDb ?? null,
      typed: ["-6,5 dB", -6.5],
      reset: 0,
      refused: "Type a level up to +6 dB",
      vertical: false,
    });
    const pan = mixer.getByTestId(`mixer-pan-${id}`);
    await checkMixerControl(page, agent, {
      label: `${name} pan`,
      slider: pan,
      number: pan.locator("xpath=..").locator(".value-number"),
      read: async () => (await read())?.pan ?? null,
      typed: ["12,5L", -0.25],
      reset: 0,
      refused: "Type a pan from 50L to 50R",
      vertical: true,
    });
  }
  const send = mixer.getByTestId(`mixer-send-${track.id}-${bus.id}`);
  await checkMixerControl(page, agent, {
    label: "Bass send to Room",
    slider: send,
    number: send.locator("xpath=..").locator(".value-number"),
    read: async () => (await bass())?.sends[0]?.levelDb ?? null, // typing creates the send
    typed: ["-12,5", -12.5],
    reset: -100,
    refused: "Type a level up to +6 dB",
    vertical: true,
  });

  await agent.call("mixer.setPan", { trackId: track.id, pan: -0.84 });
  await agent.call("mixer.setVolume", { trackId: track.id, volumeDb: -24.5 });
  await agent.call("send.setLevel", { trackId: track.id, returnTrackId: bus.id, levelDb: -24.5 });
  await expect(send).toHaveAttribute("aria-valuetext", "-24.5 dB");
  const panNumber = mixer.getByTestId(`mixer-pan-${track.id}`).locator("xpath=..").locator(".value-number");
  await expect(panNumber).toHaveText("42L");
  expect(await panNumber.evaluate((element) => element.scrollWidth <= element.clientWidth)).toBe(true);
  await screenshot(page, "mixer.png");
  await send.locator("xpath=..").locator(".value-number").click();
  await screenshot(page, "mixer-send-field.png");
});

test("T-161 the synth and the drum synth show all their parameters with fitting controls", async ({
  page,
  agent,
}) => {
  await page.setViewportSize({ width: 1280, height: 900 });
  for (const [instrument, trackName] of [
    ["synth", "Lead"],
    ["drumSynth", "Drums"],
  ] as const) {
    const { track } = await agent.call("track.create", { kind: "midi", name: trackName });
    const { device } = await agent.call("device.addInstrument", { trackId: track.id, pluginId: instrument });
    const { parameters } = await agent.call("device.listParameters", { deviceId: device.id });
    if (instrument === "synth") await openUi(page);
    await page.getByTestId(`track-header-${track.id}`).click();
    const panel = page.getByRole("group", { name: `${device.name} parameters` });
    const count = (types: string[]) => parameters.filter(({ type }) => types.includes(type)).length;
    const controls = panel.getByTestId(new RegExp(`^parameter-${device.id}-`));
    await expect(controls.first()).toBeVisible();
    // The drum synth shows the parameters of one drum at a time, that of the pressed pad (T-169).
    const pads = await panel.locator(".drum-pad").all();
    expect(pads).toHaveLength(instrument === "synth" ? 0 : 8);
    const shown = { slider: 0, combobox: 0, switch: 0 };
    const ids: (string | null)[] = [];
    for (const pad of pads.length === 0 ? [null] : pads) {
      if (pad !== null) {
        await pad.click();
        await expect(pad).toHaveAttribute("aria-pressed", "true");
      }
      // The points of the graphs (T-167, T-169) are sliders too, in addition to the numbers.
      shown.slider += await panel.locator('[role="slider"]:not(.graph-point)').count();
      shown.combobox += await panel.getByRole("combobox").count();
      shown.switch += await panel.getByRole("switch").count();
      for (const control of await controls.all()) ids.push(await control.getAttribute("data-testid"));
    }
    expect(shown).toEqual({
      slider: count(["continuous", "frequency"]),
      combobox: count(["choice"]),
      switch: count(["toggle"]),
    });
    expect(ids.sort()).toEqual(parameters.map(({ id }) => `parameter-${device.id}-${id}`).sort());
    const file = instrument === "synth" ? "synth" : "drum-synth";
    await screenshot(page, `${file}.png`);
    await controls.last().scrollIntoViewIfNeeded();
    await screenshot(page, `${file}-end.png`);
  }
});
