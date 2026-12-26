// T-053 device chain view: clicking a track header shows its devices left to right in the detail panel;
// bypass, delete and reorder (drag and keyboard) each checked against project.get; devices added by an
// agent appear within 500 ms; folding is view state. Screenshot for the report.
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-053");

/** The track's devices in project.get, reduced to what the chain view changes. */
async function devicesOf(agent: EngineClient, trackId: string) {
  const track = (await agent.call("project.get", {})).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track.devices.map(({ name, bypassed }) => ({ name, bypassed }));
}

const names = async (agent: EngineClient, trackId: string) =>
  (await devicesOf(agent, trackId)).map((device) => device.name);

/** A MIDI track "Lead" with Synth, Reverb and Delay, its chain shown by clicking its header. */
async function leadWithChain(page: Page, agent: EngineClient): Promise<{ trackId: string; chain: Locator }> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Lead" });
  await agent.call("device.addInstrument", { trackId: track.id, pluginId: "synth" });
  await agent.call("device.addEffect", { trackId: track.id, pluginId: "reverb" });
  await agent.call("device.addEffect", { trackId: track.id, pluginId: "delay" });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const chain = page.getByRole("region", { name: "Lead devices" });
  await expect(chain.getByRole("listitem")).toHaveText([/Synth/, /Reverb/, /Delay/]);
  return { trackId: track.id, chain };
}

const deviceItem = (chain: Locator, name: string) => chain.getByRole("listitem", { name, exact: true });

/** Drags a device by its title bar to `x` (client px) with the mouse. */
async function dragTitle(page: Page, device: Locator, x: number): Promise<void> {
  const title = device.locator(".device-title");
  const box = await title.boundingBox();
  if (box === null) throw new Error("device not visible");
  const y = box.y + box.height / 2;
  // Grab the empty part of the name, right of the power and fold buttons.
  await page.mouse.move(box.x + box.width * 0.6, y);
  await page.mouse.down();
  await page.mouse.move(box.x + box.width * 0.6 - 10, y, { steps: 2 });
  await page.mouse.move(x, y, { steps: 5 });
  await page.mouse.up();
}

test("T-053 clicking a track header shows its devices left to right in the detail panel", async ({
  page,
  agent,
}) => {
  const { trackId, chain } = await leadWithChain(page, agent);
  await expect(page.getByRole("tab", { name: "Detail" })).toHaveAttribute("aria-selected", "true");
  // Left to right: each device starts right of the previous one, on the same row.
  const boxes = await chain.getByRole("listitem").evaluateAll((items) =>
    items.map((item) => {
      const box = item.getBoundingClientRect();
      return { left: box.left, right: box.right, top: box.top };
    }),
  );
  expect(boxes).toHaveLength(3);
  for (let i = 1; i < boxes.length; i++) {
    expect(boxes[i]?.left).toBeGreaterThan(boxes[i - 1]?.right ?? Infinity);
    expect(boxes[i]?.top).toBeCloseTo(boxes[0]?.top ?? NaN, 0);
  }
  // A clip opened in the piano roll replaces the chain; clicking the header brings it back.
  const { clip } = await agent.call("clip.createMidi", { trackId, start: 0, length: 4 });
  await page.locator(`[data-clip-id="${clip.id}"]`).dblclick();
  await expect(chain).toHaveCount(0);
  await page.getByTestId(`track-header-${trackId}`).click();
  await expect(chain).toBeVisible();
});

test("T-053 AC1 bypass in the chain view produces the expected project.get device list", async ({
  page,
  agent,
}) => {
  const { trackId, chain } = await leadWithChain(page, agent);
  const power = chain.getByRole("button", { name: "Reverb on" });
  await expect(power).toHaveAttribute("aria-pressed", "true");
  await power.click();
  await expect
    .poll(() => devicesOf(agent, trackId))
    .toEqual([
      { name: "Synth", bypassed: false },
      { name: "Reverb", bypassed: true },
      { name: "Delay", bypassed: false },
    ]);
  await expect(power).toHaveAttribute("aria-pressed", "false");
  await expect(deviceItem(chain, "Reverb")).toHaveAttribute("data-bypassed", "true");
  // One undo step.
  await agent.call("edit.undo", {});
  await expect
    .poll(async () => (await devicesOf(agent, trackId)).map((device) => device.bypassed))
    .toEqual([false, false, false]);
  await expect(power).toHaveAttribute("aria-pressed", "true");
});

test("T-053 AC1 delete in the chain view produces the expected project.get device list", async ({
  page,
  agent,
}) => {
  const { trackId, chain } = await leadWithChain(page, agent);
  await chain.getByRole("button", { name: "Remove Reverb" }).click();
  await expect.poll(() => names(agent, trackId)).toEqual(["Synth", "Delay"]);
  await expect(chain.getByRole("listitem")).toHaveText([/Synth/, /Delay/]);
  // Delete on a focused device removes it too.
  await deviceItem(chain, "Delay").focus();
  await page.keyboard.press("Delete");
  await expect.poll(() => names(agent, trackId)).toEqual(["Synth"]);
  await expect(chain.getByRole("listitem")).toHaveText([/Synth/]);
  // One undo step per removal.
  await agent.call("edit.undo", {});
  await expect.poll(() => names(agent, trackId)).toEqual(["Synth", "Delay"]);
});

test("T-053 AC1 reorder in the chain view produces the expected project.get device list", async ({
  page,
  agent,
}) => {
  // Wide enough to show all three devices with their panels (T-165, T-167): the mouse needs their titles in the window.
  await page.setViewportSize({ width: 2400, height: 720 });
  const { trackId, chain } = await leadWithChain(page, agent);
  // Delay dragged onto the left half of Reverb: it goes between Synth and Reverb.
  const reverbBox = await deviceItem(chain, "Reverb").boundingBox();
  if (reverbBox === null) throw new Error("reverb not visible");
  await dragTitle(page, deviceItem(chain, "Delay"), reverbBox.x + 10);
  await expect.poll(() => names(agent, trackId)).toEqual(["Synth", "Delay", "Reverb"]);
  await expect(chain.getByRole("listitem")).toHaveText([/Synth/, /Delay/, /Reverb/]);

  // Dragged in front of the instrument: it stays behind it (the instrument stays first).
  const synthBox = await deviceItem(chain, "Synth").boundingBox();
  if (synthBox === null) throw new Error("synth not visible");
  await dragTitle(page, deviceItem(chain, "Reverb"), synthBox.x + 5);
  await expect.poll(() => names(agent, trackId)).toEqual(["Synth", "Reverb", "Delay"]);
  await expect(chain.getByRole("listitem")).toHaveText([/Synth/, /Reverb/, /Delay/]);
  await expect(page.getByRole("alert")).toHaveCount(0);

  // Alt+ArrowRight on a focused device moves it one place; it keeps the focus.
  await deviceItem(chain, "Reverb").focus();
  await page.keyboard.press("Alt+ArrowRight");
  await expect.poll(() => names(agent, trackId)).toEqual(["Synth", "Delay", "Reverb"]);
  await expect(deviceItem(chain, "Reverb")).toBeFocused();
  // Each move is one undo step.
  await agent.call("edit.undo", {});
  await expect.poll(() => names(agent, trackId)).toEqual(["Synth", "Reverb", "Delay"]);
  await expect(chain.getByRole("listitem")).toHaveText([/Synth/, /Reverb/, /Delay/]);
});

test("T-053 AC2 a device added via RPC appears in the chain within 500 ms", async ({ page, agent }) => {
  const { trackId, chain } = await leadWithChain(page, agent);
  for (const pluginId of ["eq", "compressor", "chorus"]) {
    const started = Date.now();
    const { device } = await agent.call("device.addEffect", { trackId, pluginId });
    await expect(chain.getByTestId(`device-${device.id}`)).toBeVisible({
      timeout: Math.max(1, 500 - (Date.now() - started)),
    });
    expect(Date.now() - started).toBeLessThanOrEqual(500);
  }
  await expect(chain.getByRole("listitem")).toHaveText([
    /Synth/,
    /Reverb/,
    /Delay/,
    /EQ/,
    /Compressor/,
    /Chorus/,
  ]);
});

test("T-053 folding a device is view state: it shrinks, stays folded and changes nothing in the project", async ({
  page,
  agent,
}) => {
  const { trackId, chain } = await leadWithChain(page, agent);
  const before = await agent.call("project.get", {});
  const reverb = deviceItem(chain, "Reverb");
  const fold = reverb.getByRole("button", { name: "Show Reverb panel" });
  await expect(fold).toHaveAttribute("aria-expanded", "true");
  const wide = (await reverb.boundingBox())?.width ?? 0;
  await fold.click();
  await expect(fold).toHaveAttribute("aria-expanded", "false");
  await expect(reverb).toHaveAttribute("data-collapsed", "true");
  expect((await reverb.boundingBox())?.width ?? Infinity).toBeLessThan(wide / 2);
  // Folding sent no command.
  expect(await agent.call("project.get", {})).toEqual(before);

  // Another track's chain and back: still folded. Double-clicking the title bar unfolds it.
  const { track: other } = await agent.call("track.create", { kind: "audio", name: "Vox" });
  await page.getByTestId(`track-header-${other.id}`).click();
  await expect(page.getByRole("region", { name: "Vox devices" })).toContainText("No devices on Vox.");
  await page.getByTestId(`track-header-${trackId}`).click();
  await expect(reverb).toHaveAttribute("data-collapsed", "true");
  await reverb.locator(".device-name").dblclick();
  await expect(reverb).toHaveAttribute("data-collapsed", "false");
  await reverb.locator(".device-name").dblclick();
  await expect(reverb).toHaveAttribute("data-collapsed", "true");

  mkdirSync(reportDir, { recursive: true });
  await chain.getByRole("button", { name: "Delay on" }).click();
  await expect(deviceItem(chain, "Delay")).toHaveAttribute("data-bypassed", "true");
  await page.screenshot({ path: resolve(reportDir, "device-chain.png") });
});

test("T-138 a track with a rack is shown, and the UI follows changes to its layers", async ({
  page,
  agent,
}) => {
  const errors: string[] = [];
  page.on("pageerror", (error) => errors.push(error.message));
  const { trackId, chain } = await leadWithChain(page, agent);

  const { layerId } = await agent.call("rack.create", { trackId });
  await expect(chain.getByRole("listitem")).toHaveText([/Instrument Rack/, /Reverb/, /Delay/]);
  if (layerId === undefined) throw new Error("the instrument did not become a layer");
  await agent.call("layer.add", { trackId, name: "Second" });
  await agent.call("mixer.setVolume", { trackId: layerId, volumeDb: -6 });
  await agent.call("track.setMute", { trackId: layerId, muted: true });
  // Layers are not tracks: there is still one header, and it is not muted.
  await expect(page.getByTestId(/^track-header-/)).toHaveCount(1);
  await expect(
    page.getByTestId(`track-header-${trackId}`).getByRole("button", { name: /mute/i }),
  ).toHaveAttribute("aria-pressed", "false");

  await deviceItem(chain, "Instrument Rack").locator(".device-title").click();
  await page.keyboard.press("Delete");
  await expect(chain.getByRole("listitem")).toHaveText([/Reverb/, /Delay/]);
  expect((await agent.call("project.get", {})).tracks[0]?.layers).toBeUndefined();
  expect(errors).toEqual([]);
});
