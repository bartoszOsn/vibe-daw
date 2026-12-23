// T-101 live drag gestures: while a control is dragged, the engine already has the new value (and the
// sound changes) before the mouse button is released; the whole drag is still one undo step.
// AC1: track volume drag while the transport plays: project.get and mixer.getMeters change mid-drag.
// AC2: clip gain, clip fade-in, a send level and a device parameter: the engine value changes mid-drag.
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { Locator, Page } from "@playwright/test";
import type { Clip } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

/** Presses the mouse on the centre of `locator` and moves by (dx, dy) in small steps, without releasing. */
async function pressAndMove(page: Page, locator: Locator, dx: number, dy: number): Promise<void> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("control not visible");
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x + dx, y + dy, { steps: 12 });
}

async function trackState(agent: EngineClient, trackId: string) {
  const track = (await agent.call("project.get", {})).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track;
}

async function trackPeak(agent: EngineClient, trackId: string): Promise<number> {
  const meters = await agent.call("mixer.getMeters", {});
  return meters.tracks.find((meter) => meter.trackId === trackId)?.peakDb ?? -160;
}

async function undoDescription(agent: EngineClient): Promise<string | undefined> {
  return (await agent.call("edit.getHistory", {})).undoDescription;
}

/** A MIDI track "Synth" with the built-in synth playing a held chord in a loop. */
async function playingSynth(
  agent: EngineClient,
): Promise<{ trackId: string; deviceId: string; name: string }> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Synth" });
  const { device } = await agent.call("device.addInstrument", { trackId: track.id, pluginId: "synth" });
  const { clip } = await agent.call("clip.createMidi", {
    trackId: track.id,
    start: 0,
    length: 8,
    name: "Chord",
  });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [60, 64, 67].map((pitch) => ({ pitch, start: 0, length: 8, velocity: 110 })),
  });
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 8 });
  return { trackId: track.id, deviceId: device.id, name: device.name };
}

test.afterEach(async ({ page, agent }) => {
  await page.mouse.up();
  await agent.call("transport.stop", {});
  // No gesture may end with a failed command.
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-101 AC1 dragging the track volume while playing changes the engine level before the mouse is released", async ({
  page,
  agent,
}) => {
  const { trackId } = await playingSynth(agent);
  await openUi(page);
  await agent.call("transport.play", {});
  await expect.poll(() => trackPeak(agent, trackId), { timeout: 10_000 }).toBeGreaterThan(-30);
  const loud = await trackPeak(agent, trackId);

  const slider = page.getByRole("slider", { name: "Synth volume" });
  const width = (await slider.boundingBox())?.width ?? 0;
  // Relative drag: the slider's width is the whole fader travel; 0 dB sits at ~79 %, so -60 % is about -37 dB.
  await pressAndMove(page, slider, -0.6 * width, 0);

  // Mouse still down: the engine already has the new volume and the measured level falls with it.
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBeLessThan(-20);
  await expect.poll(() => trackPeak(agent, trackId), { timeout: 10_000 }).toBeLessThan(loud - 15);
  const midDrag = (await trackState(agent, trackId)).volumeDb;
  console.log(`T-101 AC1: peak ${loud.toFixed(1)} dBFS before, volume ${String(midDrag)} dB mid-drag`);
  await expect(slider).toHaveAttribute("aria-valuetext", /^-\d+\.\d dB$/);

  await page.mouse.up();
  // The whole drag is one undo step that restores 0 dB.
  await expect.poll(() => undoDescription(agent)).toBe("mixer.setVolume");
  const released = (await trackState(agent, trackId)).volumeDb;
  expect(released).toBeLessThan(-20);
  await expect(slider).toHaveAttribute("aria-valuetext", `${released.toFixed(1)} dB`);
  await agent.call("edit.undo", {});
  expect((await trackState(agent, trackId)).volumeDb).toBe(0);
  expect(await undoDescription(agent)).toBe("transport.setLoop");
  await expect(slider).toHaveAttribute("aria-valuetext", "0.0 dB");
});

test("T-101 AC2 dragging a device parameter changes it in the engine before the mouse is released", async ({
  page,
  agent,
}) => {
  const { trackId, deviceId, name } = await playingSynth(agent);
  const before = (await agent.call("device.getParameter", { deviceId, parameterId: "level" })).parameter;
  await openUi(page);
  await agent.call("transport.play", {});
  await page.getByTestId(`track-header-${trackId}`).click();
  const slider = page
    .getByRole("region", { name: "Synth devices" })
    .getByRole("slider", { name: `${name} Level` });
  await expect(slider).toHaveAttribute("aria-valuetext", before.text);
  const width = (await slider.boundingBox())?.width ?? 0;

  await pressAndMove(page, slider, -0.5 * width, 0);
  const level = async () =>
    (await agent.call("device.getParameter", { deviceId, parameterId: "level" })).parameter.normalized;
  await expect.poll(level).toBeLessThan(before.normalized - 0.2);

  await page.mouse.up();
  await expect.poll(() => undoDescription(agent)).toBe("device.setParameter");
  await agent.call("edit.undo", {});
  expect(await level()).toBeCloseTo(before.normalized, 6);
  expect(await undoDescription(agent)).toBe("transport.setLoop");
});

test("T-101 AC2 dragging a send knob changes the send level before the mouse is released", async ({
  page,
  agent,
}) => {
  const { trackId } = await playingSynth(agent);
  const { track: returnTrack } = await agent.call("track.create", { kind: "return" });
  await agent.call("send.add", { trackId, returnTrackId: returnTrack.id, levelDb: -30 });
  await openUi(page);
  await page.getByRole("tab", { name: "Mixer" }).click();
  const knob = page.getByRole("slider", { name: `Synth send to ${returnTrack.name}` });
  await expect(knob).toHaveAttribute("aria-valuetext", "-30.0 dB");
  const level = async () => (await trackState(agent, trackId)).sends[0]?.levelDb ?? null;

  await pressAndMove(page, knob, 0, -60);
  await expect.poll(level).toBeGreaterThan(-20);
  await page.mouse.up();
  await expect.poll(() => undoDescription(agent)).toBe("send.setLevel");
  await agent.call("edit.undo", {});
  expect(await level()).toBe(-30);
  expect(await undoDescription(agent)).toBe("send.add");

  // From "no send": the drag creates the send live and is still one undo step (undo removes the send).
  await agent.call("edit.undo", {});
  await expect(knob).toHaveAttribute("aria-valuetext", "minus infinity dB");
  await pressAndMove(page, knob, 0, -120);
  await expect.poll(level).not.toBeNull();
  const first = (await level()) ?? -100;
  await page.mouse.move(0, 0, { steps: 1 }); // moving on keeps changing the level live
  await expect.poll(level).not.toBe(first);
  await page.mouse.up();
  await expect.poll(() => undoDescription(agent)).toBe("send.add");
  await agent.call("edit.undo", {});
  expect(await level()).toBeNull();
});

/** Writes a 2 s, 16-bit mono 220 Hz sine WAV at 0.5 and returns its path. */
function writeSine(dir: string): string {
  const rate = 48000;
  const frames = rate * 2;
  const buffer = Buffer.alloc(44 + frames * 2);
  buffer.write("RIFF", 0, "ascii");
  buffer.writeUInt32LE(36 + frames * 2, 4);
  buffer.write("WAVEfmt ", 8, "ascii");
  buffer.writeUInt32LE(16, 16);
  buffer.writeUInt16LE(1, 20);
  buffer.writeUInt16LE(1, 22);
  buffer.writeUInt32LE(rate, 24);
  buffer.writeUInt32LE(rate * 2, 28);
  buffer.writeUInt16LE(2, 32);
  buffer.writeUInt16LE(16, 34);
  buffer.write("data", 36, "ascii");
  buffer.writeUInt32LE(frames * 2, 40);
  for (let i = 0; i < frames; i++)
    buffer.writeInt16LE(Math.round(0.5 * Math.sin((2 * Math.PI * 220 * i) / rate) * 32767), 44 + i * 2);
  const path = join(dir, "sine.wav");
  writeFileSync(path, buffer);
  return path;
}

test("T-101 AC2 dragging the clip gain and fade-in handles changes the clip before the mouse is released", async ({
  page,
  agent,
}) => {
  const dir = mkdtempSync(join(tmpdir(), "vibe-t101-"));
  try {
    const { track } = await agent.call("track.create", { kind: "audio", name: "Loop" });
    const { clip } = await agent.call("clip.importAudio", {
      trackId: track.id,
      filePath: writeSine(dir),
      start: 0,
    });
    await agent.call("transport.setLoop", { enabled: true, start: 0, length: clip.length });
    await openUi(page);
    await agent.call("transport.play", {});
    const clipNow = async (): Promise<Clip> => {
      const found = (await trackState(agent, track.id)).clips.find((candidate) => candidate.id === clip.id);
      if (found === undefined) throw new Error("clip gone");
      return found;
    };
    // Zoom in until the handles show (they need a selected clip at least 48 px wide), then select it.
    const element = page.locator(`.clip[data-clip-id="${clip.id}"]`);
    await page.mouse.move(0, 0);
    for (let step = 0; step < 4; step++) await page.keyboard.press("+");
    await element.locator(".clip-title").click();
    const gainHandle = element.getByTestId("clip-gain-handle");
    await expect(gainHandle).toBeVisible();

    // Gain: 0.5 dB per pixel, dragging down lowers it.
    await pressAndMove(page, gainHandle, 0, 20);
    await expect.poll(async () => (await clipNow()).gainDb ?? 0).toBeLessThan(-5);
    await page.mouse.up();
    await expect.poll(() => undoDescription(agent)).toBe("clip.setGain");
    const gain = (await clipNow()).gainDb ?? 0;
    await expect(element.getByTestId("clip-audio")).toHaveAttribute("data-gain-db", String(gain));

    // Fade-in: dragging right lengthens it.
    const fadeHandle = element.getByTestId("clip-fade-in-handle");
    const clipWidth = (await element.boundingBox())?.width ?? 0;
    await pressAndMove(page, fadeHandle, clipWidth / 4, 0);
    await expect.poll(async () => (await clipNow()).fadeIn ?? 0).toBeGreaterThan(0.2);
    await page.mouse.up();
    await expect.poll(() => undoDescription(agent)).toBe("clip.setFades");

    // One undo step each, back to the values from before each drag.
    await agent.call("edit.undo", {});
    expect((await clipNow()).fadeIn ?? 0).toBe(0);
    expect((await clipNow()).gainDb).toBe(gain);
    await agent.call("edit.undo", {});
    expect((await clipNow()).gainDb ?? 0).toBe(0);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

// T-107: as during a breakpoint drag (T-102), Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y with the button down on a fader do
// nothing (the drag's step is not finished); an agent's edit.undo undoes the drag so far, the drag goes on.
test("T-107 undo during a fader drag leaves the volume and the history exact", async ({ page, agent }) => {
  const { trackId } = await playingSynth(agent);
  await openUi(page);
  const slider = page.getByRole("slider", { name: "Synth volume" });
  const box = await slider.boundingBox();
  if (box === null) throw new Error("slider not visible");
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 0.4 * box.width, y, { steps: 12 });
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBeLessThan(-10);
  // T-114: live updates are rate-limited (LIVE_UPDATE_INTERVAL_MS), so the poll above can see an intermediate value
  // while the drag's latest value is still on its way; it then landed after the agent's edit.undo below (seen
  // as -18.25 instead of 0 dB). Wait until the engine's volume has settled on the drag's last value.
  await expect
    .poll(async () => {
      const before = (await trackState(agent, trackId)).volumeDb;
      await page.waitForTimeout(250);
      return (await trackState(agent, trackId)).volumeDb === before;
    })
    .toBe(true);

  await page.keyboard.press("ControlOrMeta+z");
  await page.keyboard.press("ControlOrMeta+Shift+z");
  await page.keyboard.press("ControlOrMeta+y");
  expect(await undoDescription(agent)).toBe("transport.setLoop");
  expect((await trackState(agent, trackId)).volumeDb).toBeLessThan(-10);

  // An agent's edit.undo undoes the drag so far (the loop stays set); the next move drags on.
  const undone = await agent.call("edit.undo", {});
  expect(undone.applied).toBe(true);
  expect((await trackState(agent, trackId)).volumeDb).toBe(0);
  expect(await undoDescription(agent)).toBe("transport.setLoop");
  await page.mouse.move(x - 0.6 * box.width, y, { steps: 6 });
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBeLessThan(-20);
  await page.mouse.up();
  await expect.poll(() => undoDescription(agent)).toBe("mixer.setVolume");

  // Ctrl+Z after the release undoes the rest of the drag, back to 0 dB.
  await page.keyboard.press("ControlOrMeta+z");
  await expect.poll(() => undoDescription(agent)).toBe("transport.setLoop");
  expect((await trackState(agent, trackId)).volumeDb).toBe(0);
  await expect(slider).toHaveAttribute("aria-valuetext", "0.0 dB");
});

// T-107 review: a fader unmounted mid-drag (here the mixer hidden with Ctrl+Alt+M) ends its gesture at once with
// the last value (one undo step), so Ctrl+Z is not swallowed afterwards until the engine's idle timeout.
test("T-107 a fader unmounted mid-drag ends its gesture; Ctrl+Z then undoes the drag", async ({
  page,
  agent,
}) => {
  const { trackId } = await playingSynth(agent);
  await openUi(page);
  await page.keyboard.press("Control+Alt+m");
  const slider = page.getByTestId(`mixer-volume-${trackId}`);
  await expect(slider).toBeVisible();
  const width = (await slider.boundingBox())?.width ?? 0;
  await pressAndMove(page, slider, -0.4 * width, 0);
  await expect.poll(async () => (await trackState(agent, trackId)).volumeDb).toBeLessThan(-10);
  expect(await undoDescription(agent)).toBe("transport.setLoop");

  await page.keyboard.press("Control+Alt+m");
  await expect(slider).toHaveCount(0);
  await expect.poll(() => undoDescription(agent)).toBe("mixer.setVolume");
  expect((await trackState(agent, trackId)).volumeDb).toBeLessThan(-10);
  await page.mouse.up();

  await page.keyboard.press("ControlOrMeta+z");
  await expect.poll(() => undoDescription(agent)).toBe("transport.setLoop");
  expect((await trackState(agent, trackId)).volumeDb).toBe(0);
});
