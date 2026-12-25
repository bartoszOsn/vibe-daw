// T-054 device parameter controls: every parameter of an expanded device in the chain view gets a slider
// with the engine's display text; drag, keys, wheel and double-click each send one device.setParameter
// (one undo step); the preset menu calls device.loadPreset; the "Edit" button calls device.openEditor
// and disappears on not_supported (headless engine in these tests). Every result checked against the
// engine. Screenshot for the report.
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { DeviceParameter } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-054");

/** The test VST3 folder of the build the engine binary belongs to (single-config Debug build). */
function testPluginsDir(): string {
  const fromEnv = process.env["VIBE_TEST_PLUGINS_DIR"];
  if (fromEnv !== undefined) return fromEnv;
  const bin = resolve(repoRoot, process.env["VIBE_ENGINE_BIN"] ?? "build/linux-debug/bin/vibe-engine");
  return resolve(dirname(dirname(bin)), "test-plugins", "Debug", "VST3");
}

/** Catalogue id of a scanned test plugin (scans the test folder first). */
async function testPlugin(agent: EngineClient, name: string): Promise<string> {
  await agent.call("plugins.scan", { paths: [testPluginsDir()] }, { timeoutMs: 60_000 });
  const { plugins } = await agent.call("plugins.list", {});
  const plugin = plugins.find((candidate) => candidate.name === name);
  if (plugin === undefined) throw new Error(`${name} was not scanned`);
  return plugin.id;
}

async function parameterNamed(agent: EngineClient, deviceId: string, name: string): Promise<DeviceParameter> {
  const { parameters } = await agent.call("device.listParameters", { deviceId });
  const parameter = parameters.find((candidate) => candidate.name === name);
  if (parameter === undefined) throw new Error(`${name} not found`);
  return parameter;
}

async function engineParameter(agent: EngineClient, deviceId: string, parameterId: string) {
  return (await agent.call("device.getParameter", { deviceId, parameterId })).parameter;
}

/** An audio track "Bus" with VibeTestGain, its chain shown by clicking its header. */
async function gainOnTrack(page: Page, agent: EngineClient) {
  const pluginId = await testPlugin(agent, "VibeTestGain");
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId });
  const gain = await parameterNamed(agent, device.id, "Gain");
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const chain = page.getByRole("region", { name: "Bus devices" });
  const slider = chain.getByRole("slider", { name: "VibeTestGain Gain" });
  await expect(slider).toHaveAttribute("aria-valuetext", gain.text);
  return { trackId: track.id, deviceId: device.id, gain, chain, slider };
}

/** Drags a slider horizontally by `dx` pixels with the mouse, starting at its centre. */
async function dragBy(page: Page, slider: Locator, dx: number): Promise<void> {
  const box = await slider.boundingBox();
  if (box === null) throw new Error("slider not visible");
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x + dx / 2, y, { steps: 3 });
  await page.mouse.move(x + dx, y, { steps: 3 });
  await page.mouse.up();
}

test("T-054 AC1 dragging the gainDb control of VibeTestGain changes device.getParameter and shows the engine's text", async ({
  page,
  agent,
}) => {
  const { deviceId, gain, slider } = await gainOnTrack(page, agent);
  expect(gain.text).toBe("0.0 dB");
  await dragBy(page, slider, -40);
  // The engine's value changed ...
  await expect
    .poll(async () => (await engineParameter(agent, deviceId, gain.id)).normalized)
    .toBeLessThan(gain.normalized - 0.01);
  // ... and the control shows exactly the engine's display text for it (once the list is refreshed).
  const after = await engineParameter(agent, deviceId, gain.id);
  expect(after.text).not.toBe(gain.text);
  await expect(slider).toHaveAttribute("aria-valuetext", after.text);
  await expect(slider).toHaveText(after.text);
  // One drag is one undo step: one undo brings back the value from before the drag.
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await engineParameter(agent, deviceId, gain.id)).text).toBe(gain.text);
  await expect(slider).toHaveText(gain.text);
});

test("T-054 keys, wheel and double-click each send one change; double-click resets to the default", async ({
  page,
  agent,
}) => {
  let endedGestures = 0;
  page.on("websocket", (socket) =>
    socket.on("framesent", ({ payload }) => {
      if (typeof payload === "string" && payload.includes('"phase":"end"')) endedGestures += 1;
    }),
  );
  const { deviceId, gain, slider } = await gainOnTrack(page, agent);
  const value = async () => (await engineParameter(agent, deviceId, gain.id)).normalized;
  // VibeTestGain: -60..+12 dB, linear, so 1 % of the range is 0.72 dB.
  await slider.focus();
  await page.keyboard.press("ArrowUp");
  await expect.poll(value).toBeCloseTo(gain.normalized + 0.01, 4);
  await expect(slider).toHaveText("0.7 dB");
  // Wheel over the focused slider: three notches up, sent as one change when the wheel rests.
  const box = await slider.boundingBox();
  if (box === null) throw new Error("slider not visible");
  await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
  for (let notch = 0; notch < 3; notch++) await page.mouse.wheel(0, -100);
  await expect.poll(value).toBeCloseTo(gain.normalized + 0.04, 4);
  await expect(slider).toHaveText("2.9 dB");
  // T-161: the engine's text shows already while the wheel turns, so wait for the gesture to end before undoing it.
  await expect.poll(() => endedGestures).toBe(1);
  await agent.call("edit.undo", {});
  await expect.poll(value).toBeCloseTo(gain.normalized + 0.01, 4); // the whole wheel gesture undone
  await expect(slider).toHaveText("0.7 dB"); // keys act on the shown value, so wait for the undo to show
  // Double-click resets to the plugin's default (0 dB).
  await page.keyboard.press("PageUp");
  await expect.poll(value).toBeCloseTo(gain.normalized + 0.11, 4);
  await slider.dblclick();
  await expect.poll(async () => (await engineParameter(agent, deviceId, gain.id)).text).toBe("0.0 dB");
  await expect(slider).toHaveText("0.0 dB");
});

test("T-054 AC2 choosing a preset calls device.loadPreset and the controls update", async ({
  page,
  agent,
}) => {
  const pluginId = await testPlugin(agent, "VibeTestSynth");
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { device } = await agent.call("device.addInstrument", { trackId: track.id, pluginId });
  const before = await parameterNamed(agent, device.id, "Gain");
  const sent: string[] = [];
  page.on("websocket", (socket) =>
    socket.on("framesent", ({ payload }) => {
      if (typeof payload === "string" && payload.includes('"device.loadPreset"')) sent.push(payload);
    }),
  );
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const chain = page.getByRole("region", { name: "Keys devices" });
  const slider = chain.getByRole("slider", { name: "VibeTestSynth Gain" });
  await expect(slider).toHaveText(before.text);
  const presets = chain.getByRole("combobox", { name: "VibeTestSynth preset" });
  await expect(presets.getByRole("option")).toHaveText(["Load preset…", "Default", "Quiet"]);
  await presets.selectOption({ label: "Quiet" });
  // VibeTestSynth's "Quiet" program sets Gain to 0.125.
  await expect
    .poll(async () => (await engineParameter(agent, device.id, before.id)).normalized)
    .toBeCloseTo(0.125, 4);
  expect(sent).toHaveLength(1);
  expect(JSON.parse(sent[0] ?? "{}")).toMatchObject({
    method: "device.loadPreset",
    params: { deviceId: device.id, presetId: "program:1" },
  });
  const after = await engineParameter(agent, device.id, before.id);
  await expect(slider).toHaveText(after.text);
  await expect(slider).toHaveAttribute("aria-valuenow", String(after.normalized));
  await expect(presets).toHaveValue(""); // the menu loads presets; it does not claim which one is current
});

test("T-054 AC3 a parameter changed via RPC updates the control within 500 ms", async ({ page, agent }) => {
  const { deviceId, gain, slider } = await gainOnTrack(page, agent);
  const { parameter } = await agent.call("device.setParameter", {
    deviceId,
    parameterId: gain.id,
    value: -12,
  });
  const started = Date.now();
  await expect(slider).toHaveText(parameter.text, { timeout: 500 });
  expect(Date.now() - started).toBeLessThan(500);
  await expect(slider).toHaveText("-12.0 dB");
  // Undo by the agent shows up the same way.
  await agent.call("edit.undo", {});
  await expect(slider).toHaveText(gain.text, { timeout: 500 });
});

test("T-054 built-in devices list their parameters; Edit is hidden for built-ins and after not_supported", async ({
  page,
  agent,
}) => {
  const gainId = await testPlugin(agent, "VibeTestGain");
  const { track } = await agent.call("track.create", { kind: "midi", name: "Lead" });
  await agent.call("device.addInstrument", { trackId: track.id, pluginId: "synth" });
  const { device: reverb } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "reverb" });
  const { device: gain } = await agent.call("device.addEffect", { trackId: track.id, pluginId: gainId });
  const reverbParameters = (await agent.call("device.listParameters", { deviceId: reverb.id })).parameters;
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const chain = page.getByRole("region", { name: "Lead devices" });
  const reverbList = chain.getByRole("group", { name: "Reverb parameters" });
  // Its panel (T-165) shows them all, and two points in the graph.
  await expect(reverbList.locator(".device-parameter").getByRole("slider")).toHaveCount(
    reverbParameters.length,
  );
  await expect(reverbList.getByRole("slider")).toHaveCount(reverbParameters.length + 2);
  for (const parameter of reverbParameters) {
    await expect(
      reverbList.getByRole("slider", { name: `Reverb ${parameter.name}`, exact: true }),
    ).toHaveAttribute("aria-valuetext", parameter.text);
  }
  // Built-ins have no editor window and no presets.
  await expect(chain.getByRole("button", { name: "Edit Reverb" })).toHaveCount(0);
  await expect(chain.getByRole("combobox", { name: "Reverb preset" })).toHaveCount(0);
  // Screenshot for the report: synth, reverb and the VST3 effect with their controls.
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "device-parameters.png") });
  // The headless test engine cannot show windows: the button calls device.openEditor, the engine answers
  // not_supported (headless) and the button disappears without an error message.
  const edit = chain.getByRole("button", { name: `Edit ${gain.name}` });
  await expect(edit).toBeVisible();
  await edit.click();
  await expect(edit).toHaveCount(0);
  await expect(page.getByRole("alert")).toHaveCount(0);
});
