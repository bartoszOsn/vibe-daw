// T-102 live breakpoint drags: while a breakpoint in an automation lane is dragged (or a new one is held
// down), the engine already has the new points (automation.get) and plays them (the measured level
// changes) before the mouse button is released; the whole drag is still one undo step.
// AC1: dragging a volume breakpoint while the transport plays.
import type { Locator, Page } from "@playwright/test";
import type { AutomationPoint } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

/** Vertical inset of the point area inside the lane (--space-3), as in automation.spec.ts. */
const AREA_INSET_PX = 6;

async function volumePoints(agent: EngineClient, trackId: string): Promise<readonly AutomationPoint[]> {
  return (await agent.call("automation.get", { trackId, target: "volume" })).lane.points;
}

async function trackPeak(agent: EngineClient, trackId: string): Promise<number> {
  const meters = await agent.call("mixer.getMeters", {});
  return meters.tracks.find((meter) => meter.trackId === trackId)?.peakDb ?? -160;
}

async function undoDescription(agent: EngineClient): Promise<string | undefined> {
  return (await agent.call("edit.getHistory", {})).undoDescription;
}

/**
 * A MIDI track "Synth" with the built-in synth playing a held chord in a loop; `setup` runs before the
 * loop is set, so transport.setLoop is the newest undo step.
 */
async function playingSynth(
  agent: EngineClient,
  setup?: (trackId: string) => Promise<unknown>,
): Promise<string> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Synth" });
  await agent.call("device.addInstrument", { trackId: track.id, pluginId: "synth" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start: 0, length: 8 });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [60, 64, 67].map((pitch) => ({ pitch, start: 0, length: 8, velocity: 110 })),
  });
  if (setup !== undefined) await setup(track.id);
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 8 });
  return track.id;
}

async function showAutomation(page: Page, trackId: string): Promise<Locator> {
  await page.evaluate(() => {
    if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  });
  await page.keyboard.press("a");
  const lane = page.getByTestId(`automation-lane-${trackId}`);
  await expect(lane).toBeVisible();
  return lane;
}

/** Client y of a lane level (0 bottom .. 1 top) inside `lane`. */
async function laneY(lane: Locator, level: number): Promise<number> {
  const box = await lane.boundingBox();
  if (box === null) throw new Error("lane not visible");
  const height = box.height - 1 - 2 * AREA_INSET_PX; // 1 px top border
  return box.y + 1 + AREA_INSET_PX + (1 - level) * height;
}

/** Tracktion's fader position of a dB value (automationModel.valueToLevel). */
const faderLevel = (db: number): number => Math.exp((db - 6) / 20);

test.afterEach(async ({ page, agent }) => {
  await page.mouse.up();
  await agent.call("transport.stop", {});
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-102 AC1 dragging a volume breakpoint while playing changes the engine's points and level before the mouse is released", async ({
  page,
  agent,
}) => {
  // One point at 0 dB: the whole lane is flat at 0 dB (flat before the first point).
  const trackId = await playingSynth(agent, (id) =>
    agent.call("automation.setPoints", { trackId: id, target: "volume", points: [{ beat: 1, value: 0 }] }),
  );
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await expect(lane).toHaveAttribute("data-target", "volume");
  const point = lane.getByTestId("automation-point");
  await expect(point).toHaveCount(1);

  await agent.call("transport.play", {});
  await expect.poll(() => trackPeak(agent, trackId), { timeout: 10_000 }).toBeGreaterThan(-30);
  const loud = await trackPeak(agent, trackId);

  // Press on the point and drag it down to about -40 dB, without releasing.
  const box = await point.boundingBox();
  if (box === null) throw new Error("point not visible");
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x, await laneY(lane, faderLevel(-40)), { steps: 12 });

  // Mouse still down: automation.get already has the moved point, and the level falls with it.
  await expect.poll(async () => (await volumePoints(agent, trackId))[0]?.value ?? 0).toBeLessThan(-30);
  const midDrag = await volumePoints(agent, trackId);
  expect(midDrag).toHaveLength(1);
  expect(midDrag[0]?.beat).toBe(1);
  await expect.poll(() => trackPeak(agent, trackId), { timeout: 10_000 }).toBeLessThan(loud - 20);
  console.log(
    `T-102 AC1: peak ${loud.toFixed(1)} dBFS before, point ${String(midDrag[0]?.value)} dB mid-drag, peak ${(await trackPeak(agent, trackId)).toFixed(1)} dBFS`,
  );
  // No undo step while the drag runs.
  expect(await undoDescription(agent)).toBe("transport.setLoop");

  await page.mouse.up();
  // The whole drag is one undo step that restores the point at 0 dB.
  await expect.poll(() => undoDescription(agent)).toBe("automation.setPoints");
  const released = await volumePoints(agent, trackId);
  expect(released[0]?.value).toBeLessThan(-30);
  await agent.call("edit.undo", {});
  expect(await volumePoints(agent, trackId)).toEqual([{ beat: 1, value: 0, curve: 0 }]);
  expect(await undoDescription(agent)).toBe("transport.setLoop");
  await expect(point).toHaveAttribute("data-value", "0");
});

test("T-102 a new breakpoint held down on the lane is heard before the mouse is released", async ({
  page,
  agent,
}) => {
  const trackId = await playingSynth(agent);
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  await agent.call("transport.play", {});
  await expect.poll(() => trackPeak(agent, trackId), { timeout: 10_000 }).toBeGreaterThan(-30);
  const loud = await trackPeak(agent, trackId);

  const box = await lane.boundingBox();
  if (box === null) throw new Error("lane not visible");
  const pixelsPerBeat = Number(
    await page.getByTestId("arrangement-view").getAttribute("data-pixels-per-beat"),
  );
  const x = box.x + 4 * pixelsPerBeat;
  await page.mouse.move(x, await laneY(lane, faderLevel(-6)));
  await page.mouse.down();
  // Held at the press: the point is in the engine already.
  await expect.poll(async () => (await volumePoints(agent, trackId)).length).toBe(1);
  await page.mouse.move(x, await laneY(lane, faderLevel(-45)), { steps: 10 });
  await expect.poll(async () => (await volumePoints(agent, trackId))[0]?.value ?? 0).toBeLessThan(-35);
  await expect.poll(() => trackPeak(agent, trackId), { timeout: 10_000 }).toBeLessThan(loud - 20);

  await page.mouse.up();
  await expect.poll(() => undoDescription(agent)).toBe("automation.setPoints");
  await agent.call("edit.undo", {});
  expect(await volumePoints(agent, trackId)).toHaveLength(0);
  expect(await undoDescription(agent)).toBe("transport.setLoop");
});

// Review finding 3: a lane unmounted mid-drag ends its gesture at once (not after the engine's idle timeout).
test("T-102 hiding the lanes while a breakpoint is dragged ends the gesture with one undo step", async ({
  page,
  agent,
}) => {
  const trackId = await playingSynth(agent, (id) =>
    agent.call("automation.setPoints", { trackId: id, target: "volume", points: [{ beat: 1, value: 0 }] }),
  );
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  const point = lane.getByTestId("automation-point");
  await expect(point).toHaveCount(1);

  const box = await point.boundingBox();
  if (box === null) throw new Error("point not visible");
  const x = box.x + box.width / 2;
  await page.mouse.move(x, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(x, await laneY(lane, faderLevel(-40)), { steps: 12 });
  await expect.poll(async () => (await volumePoints(agent, trackId))[0]?.value ?? 0).toBeLessThan(-30);
  expect(await undoDescription(agent)).toBe("transport.setLoop");

  // A hides the lanes while the button is still down: the lane unmounts and ends its gesture.
  await page.keyboard.press("a");
  await expect(lane).toHaveCount(0);
  await expect.poll(() => undoDescription(agent), { timeout: 5_000 }).toBe("automation.setPoints");
  expect((await volumePoints(agent, trackId))[0]?.value ?? 0).toBeLessThan(-30);
  await page.mouse.up();
  await agent.call("edit.undo", {});
  expect(await volumePoints(agent, trackId)).toEqual([{ beat: 1, value: 0, curve: 0 }]);
  expect(await undoDescription(agent)).toBe("transport.setLoop");
});

// Re-review finding R1: undo while a breakpoint is dragged. Ctrl+Z with the button down does nothing (the drag's
// step is not finished); an agent's edit.undo undoes the drag so far, and the drag goes on from the restored lane.
test("T-102 undo during a breakpoint drag leaves the lane and the history exact", async ({ page, agent }) => {
  const trackId = await playingSynth(agent, (id) =>
    agent.call("automation.setPoints", { trackId: id, target: "volume", points: [{ beat: 1, value: 0 }] }),
  );
  await openUi(page);
  const lane = await showAutomation(page, trackId);
  const point = lane.getByTestId("automation-point");
  await expect(point).toHaveCount(1);

  const box = await point.boundingBox();
  if (box === null) throw new Error("point not visible");
  const x = box.x + box.width / 2;
  await page.mouse.move(x, box.y + box.height / 2);
  await page.mouse.down();
  await page.mouse.move(x, await laneY(lane, faderLevel(-40)), { steps: 12 });
  await expect.poll(async () => (await volumePoints(agent, trackId))[0]?.value ?? 0).toBeLessThan(-30);

  // The user's Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y while the button is down: ignored.
  await page.keyboard.press("ControlOrMeta+z");
  await page.keyboard.press("ControlOrMeta+Shift+z");
  await page.keyboard.press("ControlOrMeta+y");
  expect(await undoDescription(agent)).toBe("transport.setLoop");
  expect((await volumePoints(agent, trackId))[0]?.value ?? 0).toBeLessThan(-30);

  // An agent's edit.undo: undoes the drag so far (the loop stays set), the next move drags on.
  const undone = await agent.call("edit.undo", {});
  expect(undone.applied).toBe(true);
  expect(await volumePoints(agent, trackId)).toEqual([{ beat: 1, value: 0, curve: 0 }]);
  expect(await undoDescription(agent)).toBe("transport.setLoop");
  await page.mouse.move(x, await laneY(lane, faderLevel(-50)), { steps: 6 });
  await expect.poll(async () => (await volumePoints(agent, trackId))[0]?.value ?? 0).toBeLessThan(-40);
  await page.mouse.up();
  await expect.poll(() => undoDescription(agent)).toBe("automation.setPoints");
  const released = await volumePoints(agent, trackId);
  expect(released).toHaveLength(1);
  expect(released[0]?.beat).toBe(1);
  expect(released[0]?.value).toBeLessThan(-40);
  // Ctrl+Z after the release undoes the whole drag, back to the point at 0 dB.
  await page.keyboard.press("ControlOrMeta+z");
  await expect.poll(() => undoDescription(agent)).toBe("transport.setLoop");
  expect(await volumePoints(agent, trackId)).toEqual([{ beat: 1, value: 0, curve: 0 }]);
  await expect(point).toHaveAttribute("data-value", "0");
});
