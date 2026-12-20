// T-055 track header mixer: each control (volume, pan, mute, solo) checked against project.get, one undo
// step per gesture, agent changes shown live; and the level meter rising while a synth clip plays.
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { formatVolumeDb } from "../src/mixer/mixerScale";
import { expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");

async function trackState(agent: EngineClient, trackId: string) {
  const track = (await agent.call("project.get", {})).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track;
}

async function createTrack(agent: EngineClient, name = "Synth"): Promise<string> {
  return (await agent.call("track.create", { kind: "midi", name })).track.id;
}

/**
 * Routes the UI's engine WebSocket through the test so everything the engine sends (answers and
 * project.changed alike, in order) can be held back and released later: the UI then sees its snapshots
 * late, as with a busy engine or a slow render, while the engine itself runs every command at once.
 */
async function gateEngineMessages(page: Page) {
  let held: (string | Buffer)[] | null = null;
  let deliver: ((message: string | Buffer) => void) | null = null;
  await page.routeWebSocket(/.*/, (ws) => {
    const server = ws.connectToServer();
    deliver = (message) => ws.send(message);
    server.onMessage((message) => {
      if (held !== null) held.push(message);
      else ws.send(message);
    });
  });
  return {
    hold: () => {
      held = [];
    },
    release: () => {
      const queued = held ?? [];
      held = null;
      for (const message of queued) deliver?.(message);
    },
  };
}

/** Counts the project.changed notifications with `cause` that the agent receives from now on. */
function countChanges(agent: EngineClient, cause: string): () => number {
  let count = 0;
  agent.onNotification("project.changed", (params) => {
    if (params.cause === cause) count += 1;
  });
  return () => count;
}

const volume = (page: Page, name: string) => page.getByRole("slider", { name: `${name} volume` });
const pan = (page: Page, name: string) => page.getByRole("slider", { name: `${name} pan` });

/** Drags with the mouse from the centre of `locator` by (dx, dy) in small steps. */
async function dragBy(page: Page, locator: ReturnType<Page["getByRole"]>, dx: number, dy: number) {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("control not visible");
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x + dx, y + dy, { steps: 8 });
  await page.mouse.up();
}

test("T-055 AC1 volume: drag, double-click, keyboard and agent changes match project.get volumeDb", async ({
  page,
  agent,
}) => {
  const trackId = await createTrack(agent);
  await openUi(page);
  const slider = volume(page, "Synth");
  await expect(slider).toHaveAttribute("aria-valuetext", "0.0 dB");
  await expect(slider).toContainText("0.0 dB");

  // A drag sends one mixer.setVolume on release: one undo step.
  await dragBy(page, slider, -30, 0);
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBeLessThan(-1);
  const dragged = (await trackState(agent, trackId)).volumeDb;
  expect(dragged).toBeGreaterThan(-100);
  await expect(slider).toHaveAttribute("aria-valuetext", formatVolumeDb(dragged));
  // The drag did not select-and-drag or rename the track.
  await expect(page.getByRole("textbox", { name: "Rename Synth" })).toHaveCount(0);
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBe(0);
  await expect(slider).toHaveAttribute("aria-valuetext", "0.0 dB");

  // An agent's change shows up live; double-click resets to 0 dB.
  await agent.call("mixer.setVolume", { trackId, volumeDb: -12 });
  await expect(slider).toHaveAttribute("aria-valuetext", "-12.0 dB");
  await slider.dblclick();
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBe(0);
  await expect(page.getByRole("textbox", { name: "Rename Synth" })).toHaveCount(0);

  // Keyboard: arrows 1 dB (Shift 0.1 dB), End = +6, Home = -inf, Delete = 0 dB.
  await slider.focus();
  await page.keyboard.press("ArrowDown");
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBe(-1);
  await page.keyboard.press("Shift+ArrowDown");
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBeCloseTo(-1.1, 6);
  await page.keyboard.press("End");
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBe(6);
  await expect(slider).toHaveAttribute("aria-valuetext", "+6.0 dB");
  await page.keyboard.press("Home");
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBe(-100);
  await expect(slider).toHaveAttribute("aria-valuetext", "minus infinity dB");
  await expect(slider).toContainText("-inf dB");
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBe(0);
  // Delete on the slider reset the volume; it did not delete the track.
  expect((await agent.call("track.list", {})).tracks).toHaveLength(1);
});

test("T-055 AC1 pan: knob drag, double-click, keyboard and agent changes match project.get pan", async ({
  page,
  agent,
}) => {
  const trackId = await createTrack(agent);
  await openUi(page);
  const knob = pan(page, "Synth");
  await expect(knob).toHaveAttribute("aria-valuetext", "centre");

  // Dragging up 50 px turns right by a quarter of the 200 px travel: pan 0.5, one undo step.
  await dragBy(page, knob, 0, -50);
  await expect.poll(async () => (await trackState(agent, trackId)).pan).toBeCloseTo(0.5, 6);
  await expect(knob).toHaveAttribute("aria-valuetext", "25 right");
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await trackState(agent, trackId)).pan).toBe(0);
  await expect(knob).toHaveAttribute("aria-valuetext", "centre");

  await agent.call("mixer.setPan", { trackId, pan: -0.4 });
  await expect(knob).toHaveAttribute("aria-valuetext", "20 left");
  await knob.dblclick();
  await expect.poll(async () => (await trackState(agent, trackId)).pan).toBe(0);

  await knob.focus();
  await page.keyboard.press("ArrowLeft");
  await expect.poll(async () => (await trackState(agent, trackId)).pan).toBeCloseTo(-0.02, 6);
  await page.keyboard.press("End");
  await expect.poll(async () => (await trackState(agent, trackId)).pan).toBe(1);
  await page.keyboard.press("Home");
  await expect.poll(async () => (await trackState(agent, trackId)).pan).toBe(-1);
  await expect(knob).toHaveAttribute("aria-valuetext", "50 left");
});

test("T-055 AC1 mute: the M button toggles project.get muted", async ({ page, agent }) => {
  const trackId = await createTrack(agent);
  await openUi(page);
  const mute = page.getByRole("button", { name: "Mute Synth" });
  await expect(mute).toHaveAttribute("aria-pressed", "false");
  await mute.click();
  await expect.poll(async () => (await trackState(agent, trackId)).muted).toBe(true);
  await expect(mute).toHaveAttribute("aria-pressed", "true");
  await mute.click();
  await expect.poll(async () => (await trackState(agent, trackId)).muted).toBe(false);
  await expect(mute).toHaveAttribute("aria-pressed", "false");
  // Agent changes show up live; keyboard (Enter on the focused button) works too.
  await agent.call("track.setMute", { trackId, muted: true });
  await expect(mute).toHaveAttribute("aria-pressed", "true");
  await mute.focus();
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await trackState(agent, trackId)).muted).toBe(false);
});

test("T-055 AC1 solo: the S button toggles project.get soloed", async ({ page, agent }) => {
  const trackId = await createTrack(agent);
  const otherId = await createTrack(agent, "Other");
  await openUi(page);
  const solo = page.getByRole("button", { name: "Solo Synth" });
  await expect(solo).toHaveAttribute("aria-pressed", "false");
  await solo.click();
  await expect.poll(async () => (await trackState(agent, trackId)).soloed).toBe(true);
  await expect(solo).toHaveAttribute("aria-pressed", "true");
  expect((await trackState(agent, otherId)).soloed).toBe(false);
  await solo.click();
  await expect.poll(async () => (await trackState(agent, trackId)).soloed).toBe(false);
  await agent.call("track.setSolo", { trackId: otherId, soloed: true });
  await expect(page.getByRole("button", { name: "Solo Other" })).toHaveAttribute("aria-pressed", "true");
});

test("T-055 AC2 the meter of a playing synth track rises above its idle height and falls after stop", async ({
  page,
  agent,
}) => {
  const trackId = await createTrack(agent);
  const silentId = await createTrack(agent, "Silent");
  await agent.call("device.addInstrument", { trackId });
  const { clip } = await agent.call("clip.createMidi", { trackId, start: 0, length: 8, name: "Chord" });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [60, 64, 67].map((pitch) => ({ pitch, start: 0, length: 8, velocity: 110 })),
  });
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 8 });
  await openUi(page);

  const fill = page.getByTestId(`track-meter-left-${trackId}`);
  const meter = page.getByTestId(`track-meter-${trackId}`);
  const height = async (id: string): Promise<number> =>
    (await page.getByTestId(id).boundingBox())?.height ?? 0;
  await expect(meter).toBeVisible();
  const idle = await height(`track-meter-left-${trackId}`);
  expect(idle).toBe(0);

  await agent.call("transport.play", {});
  try {
    await expect
      .poll(() => height(`track-meter-left-${trackId}`), { timeout: 10_000 })
      .toBeGreaterThan(idle + 5);
    const meterHeight = (await meter.boundingBox())?.height ?? 0;
    const playing = await height(`track-meter-left-${trackId}`);
    console.log(
      `T-055 AC2: idle ${String(idle)} px, playing ${playing.toFixed(1)} px of ${meterHeight.toFixed(1)} px`,
    );
    expect(playing).toBeLessThanOrEqual(meterHeight);
    // The track without an instrument stays silent.
    expect(await height(`track-meter-left-${silentId}`)).toBe(0);
    await expect(fill).toHaveAttribute("data-level-db", /^-?\d/);

    mkdirSync(screenshotDir, { recursive: true });
    await page.screenshot({ path: resolve(screenshotDir, "T-055-meters-playing.png") });
    await page
      .getByTestId(`track-header-${trackId}`)
      .screenshot({ path: resolve(screenshotDir, "T-055-track-header-playing.png") });
  } finally {
    await agent.call("transport.stop", {});
  }
  // No meter messages after stop: the meter falls back to its idle height on its own.
  await expect.poll(() => height(`track-meter-left-${trackId}`), { timeout: 10_000 }).toBe(idle);
});

test("T-055 AC1 volume and pan keys act on the shown value while the engine's snapshots are late", async ({
  page,
  agent,
}) => {
  const trackId = await createTrack(agent);
  const gate = await gateEngineMessages(page);
  await openUi(page);
  const slider = volume(page, "Synth");
  const knob = pan(page, "Synth");
  await expect(slider).toHaveAttribute("aria-valuetext", "0.0 dB");
  const volumeChanges = countChanges(agent, "mixer.setVolume");
  const panChanges = countChanges(agent, "mixer.setPan");

  // The UI still has the 0 dB snapshot when Delete is pressed: the reset must not be taken for a no-op.
  await slider.focus();
  gate.hold();
  await page.keyboard.press("ArrowDown");
  await expect(slider).toHaveAttribute("aria-valuetext", "-1.0 dB");
  await page.keyboard.press("Delete");
  await expect(slider).toHaveAttribute("aria-valuetext", "0.0 dB");
  await expect.poll(volumeChanges).toBe(2);
  expect((await trackState(agent, trackId)).volumeDb).toBe(0);
  // A double-click after a key works the same way.
  await page.keyboard.press("ArrowUp");
  await expect(slider).toHaveAttribute("aria-valuetext", "+1.0 dB");
  await slider.dblclick();
  await expect.poll(volumeChanges).toBe(4);
  expect((await trackState(agent, trackId)).volumeDb).toBe(0);

  await knob.focus();
  await page.keyboard.press("ArrowLeft");
  await expect(knob).toHaveAttribute("aria-valuetext", "1 left");
  await page.keyboard.press("Delete");
  await expect.poll(panChanges).toBe(2);
  expect((await trackState(agent, trackId)).pan).toBe(0);

  // Once the late snapshots arrive the controls settle on the engine's values.
  gate.release();
  await expect(slider).toHaveAttribute("aria-valuetext", "0.0 dB");
  await expect(knob).toHaveAttribute("aria-valuetext", "centre");
  // A key press on the shown value sends nothing (Delete at 0 dB).
  await slider.focus();
  await page.keyboard.press("Delete");
  await page.keyboard.press("ArrowDown");
  await expect.poll(volumeChanges).toBe(5);
  expect((await trackState(agent, trackId)).volumeDb).toBe(-1);
});

test("T-055 AC1 two quick mute and solo clicks end where they started", async ({ page, agent }) => {
  const trackId = await createTrack(agent);
  const gate = await gateEngineMessages(page);
  await openUi(page);
  const mute = page.getByRole("button", { name: "Mute Synth" });
  const solo = page.getByRole("button", { name: "Solo Synth" });
  await expect(mute).toHaveAttribute("aria-pressed", "false");
  const muteChanges = countChanges(agent, "track.setMute");
  const soloChanges = countChanges(agent, "track.setSolo");

  // Both clicks land before the UI has the first snapshot: the second one must turn it off again.
  gate.hold();
  await mute.click();
  await expect(mute).toHaveAttribute("aria-pressed", "true");
  await mute.click();
  await expect(mute).toHaveAttribute("aria-pressed", "false");
  await solo.click();
  await solo.click();
  await expect.poll(muteChanges).toBe(2);
  await expect.poll(soloChanges).toBe(2);
  const state = await trackState(agent, trackId);
  expect(state.muted).toBe(false);
  expect(state.soloed).toBe(false);

  gate.release();
  await expect(mute).toHaveAttribute("aria-pressed", "false");
  await expect(solo).toHaveAttribute("aria-pressed", "false");
  // One undo step per click: undo brings back the first click's state.
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await trackState(agent, trackId)).soloed).toBe(true);
  await expect(solo).toHaveAttribute("aria-pressed", "true");
});
