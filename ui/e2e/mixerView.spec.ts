// T-056 mixer view: return tracks, send knobs and the master strip in the bottom panel's Mixer tab, each
// checked against project.get; one undo step per gesture; agent changes shown live; device chains of
// tracks, returns and the master reachable in the detail view; screenshot for the report (AC3).
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { formatVolumeDb } from "../src/mixer/mixerScale";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-056");

async function project(agent: EngineClient) {
  return agent.call("project.get", {});
}

async function trackState(agent: EngineClient, trackId: string) {
  const track = (await project(agent)).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track;
}

/** Level of the send from `trackId` to `returnId` in project.get, or null without a send. */
async function sendLevel(agent: EngineClient, trackId: string, returnId: string): Promise<number | null> {
  const send = (await trackState(agent, trackId)).sends.find(
    (candidate) => candidate.returnTrackId === returnId,
  );
  return send?.levelDb ?? null;
}

async function masterVolume(agent: EngineClient): Promise<number> {
  return (await project(agent)).master.volumeDb;
}

/** Opens the Mixer tab and returns the mixer region. */
async function openMixer(page: Page): Promise<Locator> {
  await page.getByRole("tab", { name: "Mixer" }).click();
  await expect(page.getByRole("tab", { name: "Mixer" })).toHaveAttribute("aria-selected", "true");
  const mixer = page.getByRole("region", { name: "Mixer" });
  await expect(mixer).toBeVisible();
  return mixer;
}

async function dragBy(page: Page, locator: Locator, dx: number, dy: number) {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("control not visible");
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x + dx, y + dy, { steps: 8 });
  await page.mouse.up();
}

test("T-056 AC1 adding a return and turning a send knob produce the expected project.get sends", async ({
  page,
  agent,
}) => {
  const synthId = (await agent.call("track.create", { kind: "midi", name: "Synth" })).track.id;
  await openUi(page);
  const mixer = await openMixer(page);
  await expect(mixer.getByRole("group", { name: "Synth channel" })).toBeVisible();
  await expect(mixer.getByRole("group", { name: "Master channel" })).toBeVisible();

  // "Add return track" creates a return track (one track.create {kind: "return"}).
  await mixer.getByRole("button", { name: "Add return track" }).click();
  await expect
    .poll(async () => (await project(agent)).tracks.map((track) => [track.name, track.kind]))
    .toEqual([
      ["Synth", "midi"],
      ["Return 1", "return"],
    ]);
  const returnId = (await project(agent)).tracks[1]?.id ?? "";
  const returnStrip = mixer.getByRole("group", { name: "Return 1 channel" });
  await expect(returnStrip).toBeVisible();
  // Return tracks cannot send: no send knobs on the return strip.
  await expect(returnStrip.getByRole("slider", { name: /send to/ })).toHaveCount(0);

  // The track has a knob for the return, at -inf while there is no send.
  const knob = mixer.getByRole("slider", { name: "Synth send to Return 1" });
  await expect(knob).toHaveAttribute("aria-valuetext", "minus infinity dB");
  expect(await sendLevel(agent, synthId, returnId)).toBeNull();

  // Turning the knob (drag up) creates the send at the new level: one command, one undo step.
  await dragBy(page, knob, 0, -120);
  await expect.poll(() => sendLevel(agent, synthId, returnId)).not.toBeNull();
  const dragged = (await sendLevel(agent, synthId, returnId)) ?? 0;
  expect(dragged).toBeGreaterThan(-100);
  expect(dragged).toBeLessThanOrEqual(6);
  await expect(knob).toHaveAttribute("aria-valuetext", formatVolumeDb(dragged));
  const sends = (await trackState(agent, synthId)).sends;
  expect(sends).toEqual([{ returnTrackId: returnId, levelDb: dragged, preFader: false }]);
  await agent.call("edit.undo", {});
  await expect.poll(() => sendLevel(agent, synthId, returnId)).toBeNull();
  await expect(knob).toHaveAttribute("aria-valuetext", "minus infinity dB");

  // Keyboard: from -inf one step up goes to -60 dB (send.add), then 1 dB steps (send.setLevel), End = +6,
  // Delete = -inf. Each key press is one command.
  await knob.focus();
  await page.keyboard.press("ArrowUp");
  await expect.poll(() => sendLevel(agent, synthId, returnId)).toBe(-60);
  await page.keyboard.press("PageUp");
  await expect.poll(() => sendLevel(agent, synthId, returnId)).toBe(-54);
  await page.keyboard.press("ArrowUp");
  await expect.poll(() => sendLevel(agent, synthId, returnId)).toBe(-53);
  await page.keyboard.press("End");
  await expect.poll(() => sendLevel(agent, synthId, returnId)).toBe(6);
  await expect(knob).toHaveAttribute("aria-valuetext", "+6.0 dB");
  await page.keyboard.press("Delete");
  await expect.poll(() => sendLevel(agent, synthId, returnId)).toBe(-100);
  // Delete on the knob changed the send; it did not delete a track.
  expect((await project(agent)).tracks).toHaveLength(2);
  await agent.call("edit.undo", {});
  await expect.poll(() => sendLevel(agent, synthId, returnId)).toBe(6);

  // An agent's change shows up live.
  await agent.call("send.setLevel", { trackId: synthId, returnTrackId: returnId, levelDb: -12 });
  await expect(knob).toHaveAttribute("aria-valuetext", "-12.0 dB");

  // A second return gets its own knob (B) on the track strip; the knob sends to that return only.
  await agent.call("track.create", { kind: "return" });
  const knobB = mixer.getByRole("slider", { name: "Synth send to Return 2" });
  await expect(knobB).toHaveAttribute("aria-valuetext", "minus infinity dB");
  await knobB.focus();
  await page.keyboard.press("ArrowUp");
  const return2Id = (await project(agent)).tracks.find((track) => track.name === "Return 2")?.id ?? "";
  await expect.poll(() => sendLevel(agent, synthId, return2Id)).toBe(-60);
  expect(await sendLevel(agent, synthId, returnId)).toBe(-12);
});

test("T-056 AC1 Add return track from the arrangement and Ctrl+Alt+T; Ctrl+Alt+M toggles the mixer", async ({
  page,
  agent,
}) => {
  await agent.call("track.create", { kind: "midi", name: "Synth" });
  await openUi(page);
  await page
    .getByRole("group", { name: "Add track" })
    .getByRole("button", { name: "Add return track" })
    .click();
  await expect
    .poll(async () => (await project(agent)).tracks.map((track) => track.kind))
    .toEqual(["midi", "return"]);
  await page.getByRole("tab", { name: "Detail" }).focus();
  await page.keyboard.press("Control+Alt+t");
  await expect
    .poll(async () => (await project(agent)).tracks.map((track) => track.kind))
    .toEqual(["midi", "return", "return"]);

  // Ctrl+Alt+M shows and hides the mixer; the tabs work with the arrow keys.
  await expect(page.getByRole("region", { name: "Mixer" })).toHaveCount(0);
  await page.keyboard.press("Control+Alt+m");
  await expect(page.getByRole("region", { name: "Mixer" })).toBeVisible();
  await expect(page.getByRole("tab", { name: "Mixer" })).toHaveAttribute("aria-selected", "true");
  await page.keyboard.press("Control+Alt+m");
  await expect(page.getByRole("region", { name: "Mixer" })).toHaveCount(0);
  await page.getByRole("tab", { name: "Detail" }).focus();
  await page.keyboard.press("ArrowRight");
  await expect(page.getByRole("tab", { name: "Mixer" })).toBeFocused();
  await expect(page.getByRole("region", { name: "Mixer" })).toBeVisible();
  // The chosen tab is remembered across a reload (view state).
  await page.reload();
  await openUi(page);
  await expect(page.getByRole("region", { name: "Mixer" })).toBeVisible();
  await page.getByRole("tab", { name: "Mixer" }).focus();
  await page.keyboard.press("ArrowLeft");
  await expect(page.getByRole("tab", { name: "Detail" })).toHaveAttribute("aria-selected", "true");
});

test("T-056 AC2 master volume control changes the master volume in project.get", async ({ page, agent }) => {
  await openUi(page);
  const mixer = await openMixer(page);
  const master = mixer.getByRole("group", { name: "Master channel" });
  const volume = master.getByRole("slider", { name: "Master volume" });
  await expect(volume).toHaveAttribute("aria-valuetext", "0.0 dB");
  expect(await masterVolume(agent)).toBe(0);

  // Drag: one mixer.setVolume {trackId: "master"} on release, one undo step.
  await dragBy(page, volume, -25, 0);
  await expect.poll(() => masterVolume(agent)).toBeLessThan(-1);
  const dragged = await masterVolume(agent);
  expect(dragged).toBeGreaterThan(-100);
  await expect(volume).toHaveAttribute("aria-valuetext", formatVolumeDb(dragged));
  await agent.call("edit.undo", {});
  await expect.poll(() => masterVolume(agent)).toBe(0);
  await expect(volume).toHaveAttribute("aria-valuetext", "0.0 dB");

  // Keyboard and double-click.
  await volume.focus();
  await page.keyboard.press("ArrowDown");
  await expect.poll(() => masterVolume(agent)).toBe(-1);
  await page.keyboard.press("PageDown");
  await expect.poll(() => masterVolume(agent)).toBe(-7);
  await volume.dblclick();
  await expect.poll(() => masterVolume(agent)).toBe(0);

  // An agent's change shows up live.
  await agent.call("mixer.setVolume", { trackId: "master", volumeDb: -6 });
  await expect(volume).toHaveAttribute("aria-valuetext", "-6.0 dB");
  await expect(volume).toContainText("-6.0 dB");

  // Master pan works the same way.
  const pan = master.getByRole("slider", { name: "Master pan" });
  await pan.focus();
  await page.keyboard.press("ArrowRight");
  await expect.poll(async () => (await project(agent)).master.pan).toBeCloseTo(0.02, 9);
  await agent.call("mixer.setPan", { trackId: "master", pan: -0.5 });
  await expect(pan).toHaveAttribute("aria-valuetext", "25 left");
  // The master has no mute or solo.
  await expect(master.getByRole("button", { name: /Mute|Solo/ })).toHaveCount(0);
});

test("T-056 device chains of tracks, returns and the master open in the detail view", async ({
  page,
  agent,
}) => {
  const synthId = (await agent.call("track.create", { kind: "midi", name: "Synth" })).track.id;
  const { device } = await agent.call("device.addInstrument", { trackId: synthId });
  await agent.call("track.create", { kind: "return", name: "Reverb" });
  await openUi(page);
  const mixer = await openMixer(page);

  // Return chain (empty for now: built-in effects do not exist yet).
  await mixer.getByRole("button", { name: "Show Reverb devices" }).click();
  await expect(page.getByRole("tab", { name: "Detail" })).toHaveAttribute("aria-selected", "true");
  const returnChain = page.getByRole("region", { name: "Reverb devices" });
  await expect(returnChain).toBeFocused();
  await expect(returnChain).toContainText("No devices on Reverb.");

  // Master chain, opened from the keyboard.
  await page.getByRole("tab", { name: "Mixer" }).click();
  await page.getByRole("button", { name: "Show Master devices" }).focus();
  await page.keyboard.press("Enter");
  await expect(page.getByRole("region", { name: "Master devices" })).toBeFocused();
  await expect(page.getByRole("region", { name: "Master devices" })).toContainText("No devices on Master.");

  // Track chain: bypass and remove, one command each, and agent changes live.
  await page.getByRole("tab", { name: "Mixer" }).click();
  await page.getByRole("button", { name: "Show Synth devices" }).click();
  const chain = page.getByRole("region", { name: "Synth devices" });
  const power = chain.getByRole("button", { name: "Synth on" });
  await expect(power).toHaveAttribute("aria-pressed", "true");
  await power.click();
  await expect.poll(async () => (await trackState(agent, synthId)).devices[0]?.bypassed).toBe(true);
  await expect(power).toHaveAttribute("aria-pressed", "false");
  await agent.call("device.setBypass", { deviceId: device.id, bypassed: false });
  await expect(power).toHaveAttribute("aria-pressed", "true");
  await chain.getByRole("button", { name: "Remove Synth" }).click();
  await expect.poll(async () => (await trackState(agent, synthId)).devices).toEqual([]);
  await expect(chain).toContainText("No devices on Synth.");
  await agent.call("edit.undo", {});
  await expect(chain.getByRole("button", { name: "Synth on" })).toBeVisible();
  await chain.getByRole("button", { name: "Close devices" }).click();
  await expect(page.getByText("Double-click a MIDI clip to see its notes.")).toBeVisible();
});

test("T-056 AC3 screenshot of the mixer with returns, sends and a playing master", async ({
  page,
  agent,
}) => {
  const synthId = (await agent.call("track.create", { kind: "midi", name: "Synth" })).track.id;
  const bassId = (await agent.call("track.create", { kind: "midi", name: "Bass" })).track.id;
  await agent.call("track.create", { kind: "audio", name: "Vocals" });
  const reverbId = (await agent.call("track.create", { kind: "return", name: "Reverb" })).track.id;
  const delayId = (await agent.call("track.create", { kind: "return", name: "Delay" })).track.id;
  await agent.call("device.addInstrument", { trackId: synthId });
  const { clip } = await agent.call("clip.createMidi", {
    trackId: synthId,
    start: 0,
    length: 8,
    name: "Chord",
  });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [60, 64, 67].map((pitch) => ({ pitch, start: 0, length: 8, velocity: 110 })),
  });
  await agent.call("send.add", { trackId: synthId, returnTrackId: reverbId, levelDb: -6 });
  await agent.call("send.add", { trackId: synthId, returnTrackId: delayId, levelDb: -18 });
  await agent.call("send.add", { trackId: bassId, returnTrackId: reverbId, levelDb: -24 });
  await agent.call("mixer.setVolume", { trackId: bassId, volumeDb: -4.5 });
  await agent.call("mixer.setPan", { trackId: synthId, pan: -0.3 });
  await agent.call("mixer.setVolume", { trackId: "master", volumeDb: -1.5 });
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 8 });
  await page.setViewportSize({ width: 1280, height: 800 });
  await openUi(page);
  await page.getByRole("button", { name: "Hide browser" }).click();
  const mixer = await openMixer(page);
  await expect(mixer.getByRole("slider", { name: "Synth send to Reverb" })).toHaveAttribute(
    "aria-valuetext",
    "-6.0 dB",
  );

  await agent.call("transport.play", {});
  try {
    const masterMeter = page.getByTestId("mixer-meter-left-master");
    await expect
      .poll(async () => (await masterMeter.boundingBox())?.height ?? 0, { timeout: 10_000 })
      .toBeGreaterThan(5);
    const returnMeter = page.getByTestId(`mixer-meter-left-${reverbId}`);
    await expect
      .poll(async () => (await returnMeter.boundingBox())?.height ?? 0, { timeout: 10_000 })
      .toBeGreaterThan(5);
    mkdirSync(reportDir, { recursive: true });
    await page.screenshot({ path: resolve(reportDir, "mixer-view.png") });
    await page.getByTestId("detail-panel").screenshot({ path: resolve(reportDir, "mixer-panel.png") });
  } finally {
    await agent.call("transport.stop", {});
  }
});
