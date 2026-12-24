// T-052 device browser: categories from plugins.list, search, "Rescan plugins", double-click / Enter adds
// to the selected track, drag and drop onto a track or a device chain; every result checked against
// project.get. Screenshot for the report (AC3).
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-052");

/** The test VST3 folder of the build the engine binary belongs to (single-config Debug build). */
function testPluginsDir(): string {
  const fromEnv = process.env["VIBE_TEST_PLUGINS_DIR"];
  if (fromEnv !== undefined) return fromEnv;
  const bin = resolve(repoRoot, process.env["VIBE_ENGINE_BIN"] ?? "build/linux-debug/bin/vibe-engine");
  return resolve(dirname(dirname(bin)), "test-plugins", "Debug", "VST3");
}

/** Scans the test plugins (VibeTestSynth, VibeTestGain, VibeTestCrash) into the engine's catalogue. */
async function scanTestPlugins(agent: EngineClient): Promise<void> {
  await agent.call("plugins.scan", { paths: [testPluginsDir()] }, { timeoutMs: 60_000 });
}

async function devicesOf(agent: EngineClient, trackId: string) {
  const track = (await agent.call("project.get", {})).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track.devices.map(({ pluginId, name }) => ({ pluginId, name }));
}

const browser = (page: Page) => page.getByRole("complementary", { name: "Browser" });
const item = (page: Page, name: string) => browser(page).getByRole("option", { name, exact: true });

test("T-052 the browser lists built-in instruments, audio effects and scanned plugins", async ({
  page,
  agent,
}) => {
  await scanTestPlugins(agent);
  await openUi(page);
  const panel = browser(page);
  await expect(panel.getByRole("listbox", { name: "Instruments" }).getByRole("option")).toHaveText([
    "Synth",
    "Sampler",
    "Drum Synth",
  ]);
  await expect(panel.getByRole("listbox", { name: "Audio Effects" }).getByRole("option")).toHaveText([
    "EQ",
    "Compressor",
    "Reverb",
    "Delay",
    "Chorus",
    "Filter",
  ]);
  const plugins = panel.getByRole("listbox", { name: "Plugins" });
  await expect(plugins.getByRole("option", { name: /^VibeTestGain/ })).toBeVisible();
  await expect(plugins.getByRole("option", { name: /^VibeTestSynth/ })).toBeVisible();

  // Collapsing a category hides its items.
  await panel.getByRole("button", { name: /^Instruments/ }).click();
  await expect(panel.getByRole("listbox", { name: "Instruments" })).toHaveCount(0);
  await panel.getByRole("button", { name: /^Instruments/ }).click();
  await expect(item(page, "Synth")).toBeVisible();
});

test("T-052 AC1 searching gain shows VibeTestGain and hides the items that do not match", async ({
  page,
  agent,
}) => {
  await scanTestPlugins(agent);
  await openUi(page);
  // "Rescan plugins" scans the standard folders and the remembered test folder again with plugins.scan.
  await browser(page).getByRole("button", { name: "Rescan plugins" }).click();
  await expect(browser(page).getByRole("status")).toHaveText(/^Scan done/, { timeout: 60_000 });
  await expect(browser(page).getByRole("button", { name: "Rescan plugins" })).toBeEnabled();

  const options = browser(page).getByRole("option");
  await expect(options.filter({ hasText: "VibeTestGain" })).toBeVisible();
  expect(await options.count()).toBeGreaterThan(3);

  const search = browser(page).getByRole("searchbox", { name: "Search devices and plugins" });
  await search.fill("gain");
  await expect(options).toHaveCount(1);
  await expect(options.first()).toContainText("VibeTestGain");
  for (const hidden of ["Synth", "EQ", "Reverb"]) await expect(item(page, hidden)).toHaveCount(0);
  await expect(options.filter({ hasText: "VibeTestSynth" })).toHaveCount(0);
  // Only the category with a match is shown.
  await expect(browser(page).getByRole("listbox")).toHaveCount(1);
  await expect(browser(page).getByRole("listbox")).toHaveAccessibleName("Plugins");

  await search.fill("no such device");
  await expect(options).toHaveCount(0);
  await expect(browser(page)).toContainText("No devices or plugins match");

  // Escape clears the search and every item comes back.
  await search.press("Escape");
  await expect(search).toHaveValue("");
  await expect(item(page, "Synth")).toBeVisible();
});

test("T-052 AC2 dragging the built-in synth onto a MIDI track adds it (project.get)", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi" });
  await openUi(page);
  await item(page, "Synth").dragTo(page.getByTestId(`track-header-${track.id}`));
  await expect.poll(() => devicesOf(agent, track.id)).toEqual([{ pluginId: "synth", name: "Synth" }]);
  // The track's device chain is shown in the detail panel.
  await expect(page.getByTestId(`device-chain-${track.id}`)).toContainText("Synth");
  // One command, one undo step.
  await agent.call("edit.undo", {});
  await expect.poll(() => devicesOf(agent, track.id)).toEqual([]);

  // Dropping on the track's lane works too.
  await item(page, "Synth").dragTo(page.locator(`.track[data-track-id="${track.id}"] .lane`));
  await expect.poll(() => devicesOf(agent, track.id)).toEqual([{ pluginId: "synth", name: "Synth" }]);
});

test("T-052 the built-in sampler is added from the browser by drag and drop and by double-click", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi" });
  await openUi(page);
  await item(page, "Sampler").dragTo(page.getByTestId(`track-header-${track.id}`));
  await expect.poll(() => devicesOf(agent, track.id)).toEqual([{ pluginId: "sampler", name: "Sampler" }]);
  await expect(page.getByTestId(`device-chain-${track.id}`)).toContainText("Sampler");

  // Double-click on the synth replaces the instrument; double-click on the sampler puts it back.
  await page.getByTestId(`track-header-${track.id}`).click();
  await item(page, "Synth").dblclick();
  await expect.poll(() => devicesOf(agent, track.id)).toEqual([{ pluginId: "synth", name: "Synth" }]);
  await item(page, "Sampler").dblclick();
  await expect.poll(() => devicesOf(agent, track.id)).toEqual([{ pluginId: "sampler", name: "Sampler" }]);
});

test("T-052 an instrument dropped on an audio track is refused; effects go on audio tracks", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "audio" });
  await openUi(page);
  const header = page.getByTestId(`track-header-${track.id}`);
  await item(page, "Synth").dragTo(header);
  await item(page, "Reverb").dragTo(header);
  await expect.poll(() => devicesOf(agent, track.id)).toEqual([{ pluginId: "reverb", name: "Reverb" }]);
});

test("T-052 dropping an effect on the device chain inserts it at the drop position", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi" });
  await agent.call("device.addInstrument", { trackId: track.id, pluginId: "synth" });
  await agent.call("device.addEffect", { trackId: track.id, pluginId: "reverb" });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  // Show the chain by adding an effect with a double-click (adds to the selected track, at the end).
  await item(page, "Delay").dblclick();
  await expect
    .poll(() => devicesOf(agent, track.id))
    .toEqual([
      { pluginId: "synth", name: "Synth" },
      { pluginId: "reverb", name: "Reverb" },
      { pluginId: "delay", name: "Delay" },
    ]);
  const chain = page.getByTestId(`device-chain-${track.id}`);
  await expect(chain.getByText("Delay")).toBeVisible();

  // Dropped on the left half of the reverb: before it (after the synth).
  const reverb = chain.locator(".device").filter({ hasText: "Reverb" });
  const box = await reverb.boundingBox();
  if (box === null) throw new Error("reverb not visible");
  await item(page, "EQ").dragTo(reverb, { targetPosition: { x: 4, y: box.height / 2 } });
  await expect
    .poll(() => devicesOf(agent, track.id))
    .toEqual([
      { pluginId: "synth", name: "Synth" },
      { pluginId: "eq", name: "EQ" },
      { pluginId: "reverb", name: "Reverb" },
      { pluginId: "delay", name: "Delay" },
    ]);

  // Dropped on the left half of the instrument: still behind it.
  const synth = chain.locator(".device").filter({ hasText: "Synth" });
  await item(page, "Chorus").dragTo(synth, { targetPosition: { x: 4, y: box.height / 2 } });
  await expect
    .poll(async () => (await devicesOf(agent, track.id)).map((device) => device.pluginId))
    .toEqual(["synth", "chorus", "eq", "reverb", "delay"]);
});

test("T-052 Enter on a browser item adds it to the selected track; without a selection it says so", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi" });
  await openUi(page);
  await item(page, "Synth").focus();
  await page.keyboard.press("Enter");
  await expect(page.getByRole("alert")).toContainText("Select a track");
  expect(await devicesOf(agent, track.id)).toEqual([]);

  await page.getByTestId(`track-header-${track.id}`).click();
  const search = browser(page).getByRole("searchbox", { name: "Search devices and plugins" });
  await search.fill("comp");
  await search.press("ArrowDown");
  await expect(item(page, "Compressor")).toBeFocused();
  await page.keyboard.press("Enter");
  await expect
    .poll(() => devicesOf(agent, track.id))
    .toEqual([{ pluginId: "compressor", name: "Compressor" }]);
  // The browser keeps the focus, so the next item can be added right away.
  await expect(item(page, "Compressor")).toBeFocused();

  await search.fill("");
  await item(page, "Synth").focus();
  await page.keyboard.press("ArrowDown");
  await expect(item(page, "Sampler")).toBeFocused();
  await page.keyboard.press("ArrowDown");
  await expect(item(page, "Drum Synth")).toBeFocused();
  // ArrowDown crosses from the last instrument into the next category.
  await page.keyboard.press("ArrowDown");
  await expect(item(page, "EQ")).toBeFocused();
  await page.keyboard.press("Enter");
  await expect
    .poll(async () => (await devicesOf(agent, track.id)).map((device) => device.pluginId))
    .toEqual(["compressor", "eq"]);
});

test("T-052 AC3 screenshot of the browser with a device dropped on a MIDI track", async ({ page, agent }) => {
  await scanTestPlugins(agent);
  const { track } = await agent.call("track.create", { kind: "midi" });
  await agent.call("track.rename", { trackId: track.id, name: "Lead" });
  await agent.call("track.create", { kind: "audio" });
  await openUi(page);
  await item(page, "Synth").dragTo(page.getByTestId(`track-header-${track.id}`));
  await item(page, "Reverb").dragTo(page.getByTestId(`track-header-${track.id}`));
  await expect.poll(async () => (await devicesOf(agent, track.id)).length).toBe(2);
  await expect(page.getByTestId(`device-chain-${track.id}`)).toContainText("Reverb");
  await page.getByTestId(`track-header-${track.id}`).click();
  await item(page, "Synth").click();

  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "browser.png") });
  await browser(page).getByRole("searchbox", { name: "Search devices and plugins" }).fill("gain");
  await expect(browser(page).getByRole("option")).toHaveCount(1);
  await browser(page).screenshot({ path: resolve(reportDir, "browser-search-gain.png") });
});
