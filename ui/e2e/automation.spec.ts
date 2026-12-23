// T-078 automation lanes: A toggles automation mode (a lane under each track), the lane header chooses the
// target, a press on the lane adds a breakpoint, a drag moves one, a double-click deletes one (one
// automation.setPoints = one undo step each); automation added by an agent appears within 500 ms; the
// re-enable button switches overridden automation back on. Screenshot for the report (AC3).
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { AutomationPoint } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-078");

/** Vertical inset of the point area inside the lane (--space-3). */
const AREA_INSET_PX = 6;

async function volumePoints(
  agent: EngineClient,
  trackId: string,
  target = "volume",
): Promise<readonly AutomationPoint[]> {
  return (await agent.call("automation.get", { trackId, target })).lane.points;
}

async function newTrack(agent: EngineClient, name: string): Promise<string> {
  const { track } = await agent.call("track.create", { kind: "midi", name });
  return track.id;
}

/** Takes the focus away from controls (a select ignores A), so A reaches the arrangement. */
async function blur(page: Page): Promise<void> {
  await page.evaluate(() => {
    if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  });
}

async function showAutomation(page: Page, trackId: string): Promise<Locator> {
  await blur(page);
  await page.keyboard.press("a");
  await expect(page.getByRole("button", { name: "Automation", exact: true })).toHaveAttribute(
    "aria-pressed",
    "true",
  );
  const lane = page.getByTestId(`automation-lane-${trackId}`);
  await expect(lane).toBeVisible();
  return lane;
}

/** Client coordinates of a beat and a lane level (0 bottom .. 1 top) inside `lane`. */
async function laneSpot(
  page: Page,
  lane: Locator,
  beat: number,
  level: number,
): Promise<{ x: number; y: number }> {
  const box = await lane.boundingBox();
  if (box === null) throw new Error("lane not visible");
  const pixelsPerBeat = Number(
    await page.getByTestId("arrangement-view").getAttribute("data-pixels-per-beat"),
  );
  const height = box.height - 1 - 2 * AREA_INSET_PX; // 1 px top border
  return { x: box.x + beat * pixelsPerBeat, y: box.y + 1 + AREA_INSET_PX + (1 - level) * height };
}

/** Tracktion's fader position of a dB value (automationModel.valueToLevel). */
const faderLevel = (db: number): number => Math.exp((db - 6) / 20);

test.afterEach(async ({ page }) => {
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-078 AC1 a click on the automation lane adds a breakpoint (automation.get shows it)", async ({
  page,
  agent,
}) => {
  const trackId = await newTrack(agent, "Pad");
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await expect(lane).toHaveAttribute("data-target", "volume");

  const spot = await laneSpot(page, lane, 4, faderLevel(-12));
  await page.mouse.click(spot.x, spot.y);

  await expect.poll(() => volumePoints(agent, trackId)).toHaveLength(1);
  const [point] = await volumePoints(agent, trackId);
  expect(point?.beat).toBe(4);
  expect(point?.value).toBeGreaterThan(-12.5);
  expect(point?.value).toBeLessThan(-11.5);
  await expect(lane.getByTestId("automation-point")).toHaveCount(1);
  // T-114: the point above can still be the click's preview; the lane ignores presses until the engine's new points
  // are fetched (no stale gesture base), which made the second click a no-op now and then.
  await expect(lane).not.toHaveAttribute("data-pending", /.*/);

  // A second click adds a second point; the line then joins them.
  const second = await laneSpot(page, lane, 8, faderLevel(0));
  await page.mouse.click(second.x, second.y);
  await expect.poll(async () => (await volumePoints(agent, trackId)).map((p) => p.beat)).toEqual([4, 8]);
  await expect(lane.locator(".automation-line path")).toHaveAttribute("d", /^M0 .*L.*L.*H/);

  // Each add is exactly one undo step: two undos leave no points.
  await agent.call("edit.undo", {});
  expect((await volumePoints(agent, trackId)).map((p) => p.beat)).toEqual([4]);
  await agent.call("edit.undo", {});
  expect(await volumePoints(agent, trackId)).toHaveLength(0);
  await expect(lane.getByTestId("automation-point")).toHaveCount(0);
});

test("T-078 a new point dragged onto a neighbour's beat keeps the neighbour (makes a jump)", async ({
  page,
  agent,
}) => {
  const trackId = await newTrack(agent, "Strings");
  await agent.call("automation.setPoints", {
    trackId,
    target: "volume",
    points: [
      { beat: 0, value: -20 },
      { beat: 8, value: -6 },
    ],
  });
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await expect(lane.getByTestId("automation-point")).toHaveCount(2);

  // Press on an empty spot at beat 4, drag the new point past the neighbour at beat 8 (it stops there).
  const from = await laneSpot(page, lane, 4, faderLevel(-12));
  const to = await laneSpot(page, lane, 10, faderLevel(-12));
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 10 });
  await page.mouse.up();

  await expect.poll(async () => (await volumePoints(agent, trackId)).map((p) => p.beat)).toEqual([0, 8, 8]);
  const points = await volumePoints(agent, trackId);
  expect(points[0]?.value).toBeCloseTo(-20, 3);
  expect(points[1]?.value).toBeGreaterThan(-12.5);
  expect(points[1]?.value).toBeLessThan(-11.5);
  expect(points[2]?.value).toBeCloseTo(-6, 3);
  // One undo step restores the lane.
  await agent.call("edit.undo", {});
  expect((await volumePoints(agent, trackId)).map((p) => p.beat)).toEqual([0, 8]);
});

test("T-078 a point clicked and quickly grabbed again can be dragged", async ({ page, agent }) => {
  const trackId = await newTrack(agent, "Choir");
  await agent.call("automation.setPoints", {
    trackId,
    target: "pan",
    points: [
      { beat: 0, value: -1 },
      { beat: 4, value: 0 },
      { beat: 8, value: 1 },
    ],
  });
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await expect(lane.getByTestId("automation-point")).toHaveCount(3);

  const from = await laneSpot(page, lane, 4, 0.5);
  const to = await laneSpot(page, lane, 6, 0.5);
  // A click on the point, then at once a press on it again and a drag (no pause: within the
  // double-click time).
  await page.mouse.click(from.x, from.y);
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 10 });
  await page.mouse.up();

  await expect
    .poll(async () => (await volumePoints(agent, trackId, "pan")).map((p) => p.beat))
    .toEqual([0, 6, 8]);
  await expect(lane.getByTestId("automation-point")).toHaveCount(3);
});

test("T-078 AC1 dragging a breakpoint moves it in one undo step", async ({ page, agent }) => {
  const trackId = await newTrack(agent, "Lead");
  await agent.call("automation.setPoints", {
    trackId,
    target: "volume",
    points: [
      { beat: 0, value: -20 },
      { beat: 4, value: -6 },
      { beat: 8, value: -20 },
    ],
  });
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await expect(lane.getByTestId("automation-point")).toHaveCount(3);
  const before = (await agent.call("edit.getHistory", {})).undoDescription;

  const from = await laneSpot(page, lane, 4, faderLevel(-6));
  const to = await laneSpot(page, lane, 6, faderLevel(-6) - 0.2);
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 10 });
  await page.mouse.up();

  await expect.poll(async () => (await volumePoints(agent, trackId)).map((p) => p.beat)).toEqual([0, 6, 8]);
  const points = await volumePoints(agent, trackId);
  expect(points[0]?.value).toBeCloseTo(-20, 3);
  expect(points[2]?.value).toBeCloseTo(-20, 3);
  const expected = 20 * Math.log(faderLevel(-6) - 0.2) + 6;
  expect(points[1]?.value).toBeGreaterThan(expected - 0.5);
  expect(points[1]?.value).toBeLessThan(expected + 0.5);

  // The whole drag is one undo step.
  await agent.call("edit.undo", {});
  const undone = await volumePoints(agent, trackId);
  expect(undone.map((p) => p.beat)).toEqual([0, 4, 8]);
  expect(undone[1]?.value).toBeCloseTo(-6, 3);
  expect((await agent.call("edit.getHistory", {})).undoDescription).toBe(before);
});

test("T-078 AC1 double-clicking a breakpoint deletes it", async ({ page, agent }) => {
  const trackId = await newTrack(agent, "Keys");
  await agent.call("automation.setPoints", {
    trackId,
    target: "pan",
    points: [
      { beat: 0, value: -1 },
      { beat: 4, value: 0.5 },
      { beat: 8, value: 1 },
    ],
  });
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  // The lane shows the track's automated target (pan) without choosing it.
  await expect(lane).toHaveAttribute("data-target", "pan");
  await expect(lane.getByTestId("automation-point")).toHaveCount(3);

  await lane.locator('[data-point-index="1"]').dblclick();

  await expect
    .poll(async () => (await volumePoints(agent, trackId, "pan")).map((p) => p.beat))
    .toEqual([0, 8]);
  await expect(lane.getByTestId("automation-point")).toHaveCount(2);
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await volumePoints(agent, trackId, "pan")).length).toBe(3);
});

test("T-078 AC2 automation added via RPC appears in the lane within 500 ms", async ({ page, agent }) => {
  const trackId = await newTrack(agent, "Drums");
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await expect(lane.getByTestId("automation-point")).toHaveCount(0);

  await agent.call("automation.setPoints", {
    trackId,
    target: "volume",
    points: [
      { beat: 0, value: -100 },
      { beat: 4, value: 0 },
    ],
  });
  await expect(lane.getByTestId("automation-point")).toHaveCount(2, { timeout: 500 });
  await expect(lane.locator('[data-point-index="1"]')).toHaveAttribute("data-beat", "4");

  // Points moved by the agent follow too.
  await agent.call("automation.setPoints", {
    trackId,
    target: "volume",
    points: [{ beat: 8, value: -6 }],
  });
  await expect(lane.getByTestId("automation-point")).toHaveCount(3, { timeout: 500 });
});

test("T-078 target chooser lists sends and device parameters; A hides the lanes again", async ({
  page,
  agent,
}) => {
  const trackId = await newTrack(agent, "Synth");
  const { device } = await agent.call("device.addInstrument", { trackId, pluginId: "synth" });
  const { track: ret } = await agent.call("track.create", { kind: "return", name: "Verb" });
  await agent.call("send.add", { trackId, returnTrackId: ret.id, levelDb: -12 });
  await openUi(page);
  const lane = await showAutomation(page, trackId);

  const chooser = page.getByRole("combobox", { name: "Synth automation target" });
  await expect(chooser.locator(`option[value="send:${ret.id}"]`)).toHaveCount(1);
  const deviceTargets = (await agent.call("automation.listTargets", { trackId })).targets.filter(
    (target) => target.kind === "deviceParameter",
  );
  const parameter = deviceTargets[0];
  if (parameter === undefined) throw new Error("synth has no automatable parameter");
  expect(parameter.deviceId).toBe(device.id);
  await chooser.selectOption(parameter.target);
  await expect(lane).toHaveAttribute("data-target", parameter.target);

  // A point on the chosen device parameter: normalized value from the lane height.
  const spot = await laneSpot(page, lane, 2, 0.25);
  await page.mouse.click(spot.x, spot.y);
  await expect.poll(async () => (await volumePoints(agent, trackId, parameter.target)).length).toBe(1);
  const [point] = await volumePoints(agent, trackId, parameter.target);
  expect(point?.value).toBeCloseTo(0.25, 1);
  await expect(chooser.locator(`option[value="${parameter.target}"]`)).toHaveText(/^● /);

  await blur(page);
  await page.keyboard.press("a");
  await expect(lane).toHaveCount(0);
});

test("T-078 the re-enable button switches overridden automation back on", async ({ page, agent }) => {
  const trackId = await newTrack(agent, "Vox");
  await agent.call("automation.setPoints", {
    trackId,
    target: "volume",
    points: [
      { beat: 0, value: -12 },
      { beat: 8, value: 0 },
    ],
  });
  await agent.call("automation.setEnabled", { trackId, target: "volume", enabled: false });
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await expect(lane).toHaveAttribute("data-enabled", "false");

  await page.getByRole("button", { name: "Re-enable Volume automation" }).click();
  await expect
    .poll(async () => (await agent.call("automation.get", { trackId, target: "volume" })).lane.enabled)
    .toBe(true);
  await expect(lane).toHaveAttribute("data-enabled", "true");
  await expect(page.getByRole("button", { name: "Re-enable Volume automation" })).toHaveCount(0);
});

test("T-078 AC3 screenshot of automation lanes", async ({ page, agent }) => {
  const bass = await newTrack(agent, "Bass");
  const { clip } = await agent.call("clip.createMidi", {
    trackId: bass,
    start: 0,
    length: 16,
    name: "Bassline",
  });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [36, 36, 43, 41].map((pitch, i) => ({ pitch, start: i * 4, length: 3, velocity: 100 })),
  });
  await agent.call("automation.setPoints", {
    trackId: bass,
    target: "volume",
    points: [
      { beat: 0, value: -100 },
      { beat: 4, value: 0 },
      { beat: 12, value: 0 },
      { beat: 16, value: -24 },
    ],
  });
  const pad = await newTrack(agent, "Pad");
  await agent.call("automation.setPoints", {
    trackId: pad,
    target: "pan",
    points: [
      { beat: 0, value: -0.8 },
      { beat: 8, value: 0.8 },
      { beat: 16, value: -0.8 },
    ],
  });
  await agent.call("automation.setEnabled", { trackId: pad, target: "pan", enabled: false });
  await openUi(page);
  await showAutomation(page, bass);
  await expect(page.getByTestId(`automation-lane-${bass}`).getByTestId("automation-point")).toHaveCount(4);
  await expect(page.getByTestId(`automation-lane-${pad}`).getByTestId("automation-point")).toHaveCount(3);
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "automation-lanes.png") });
});
