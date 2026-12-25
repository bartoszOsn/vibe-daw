// T-033: audio clips in the UI. Import through the "Import audio…" action of an audio track (browser mode:
// absolute path dialog), the waveform drawn from clip.getPeaks, and the fade-in / fade-out / gain handles
// (each gesture = one command = one undo step), plus the report screenshot of audio and MIDI clips.
import { copyFileSync, mkdirSync, mkdtempSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { Clip, Project } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");
// Committed copy linked from docs/reports/T-033.md; refreshed only with VIBE_UPDATE_SCREENSHOTS=1 (ADR-024).
const reportDir = resolve(uiDir, "..", "docs", "reports", "T-033");

interface WavOptions {
  seconds: number;
  sampleRate?: number;
  channels?: number;
  /** Sine frequency in Hz. */
  frequency?: number;
}

/**
 * Writes a 16-bit PCM WAV: a sine whose level rises and falls in four bursts per second (so the waveform has
 * a visible shape), the right channel at half the level of the left. Peak level 0.8.
 */
function writeTestWav(
  path: string,
  { seconds, sampleRate = 48000, channels = 2, frequency = 220 }: WavOptions,
): void {
  const frames = Math.round(seconds * sampleRate);
  const dataBytes = frames * channels * 2;
  const buffer = Buffer.alloc(44 + dataBytes);
  buffer.write("RIFF", 0, "ascii");
  buffer.writeUInt32LE(36 + dataBytes, 4);
  buffer.write("WAVE", 8, "ascii");
  buffer.write("fmt ", 12, "ascii");
  buffer.writeUInt32LE(16, 16);
  buffer.writeUInt16LE(1, 20); // PCM
  buffer.writeUInt16LE(channels, 22);
  buffer.writeUInt32LE(sampleRate, 24);
  buffer.writeUInt32LE(sampleRate * channels * 2, 28);
  buffer.writeUInt16LE(channels * 2, 32);
  buffer.writeUInt16LE(16, 34);
  buffer.write("data", 36, "ascii");
  buffer.writeUInt32LE(dataBytes, 40);
  let offset = 44;
  for (let frame = 0; frame < frames; frame++) {
    const t = frame / sampleRate;
    const envelope = 0.8 * Math.abs(Math.sin(Math.PI * 4 * t)) ** 0.5;
    const sample = envelope * Math.sin(2 * Math.PI * frequency * t);
    for (let channel = 0; channel < channels; channel++) {
      const value = channel === 0 ? sample : sample / 2;
      buffer.writeInt16LE(Math.round(value * 32767), offset);
      offset += 2;
    }
  }
  writeFileSync(path, buffer);
}

let wavDir: string;
test.beforeAll(() => {
  wavDir = mkdtempSync(join(tmpdir(), "vibe-t033-"));
});
test.afterAll(() => {
  rmSync(wavDir, { recursive: true, force: true });
});

function testWav(name: string, options: WavOptions): string {
  const path = join(wavDir, name);
  writeTestWav(path, options);
  return path;
}

const project = (agent: EngineClient): Promise<Project> => agent.call("project.get", {});

async function clipsOf(agent: EngineClient, trackId: string): Promise<readonly Clip[]> {
  const track = (await project(agent)).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track.clips;
}

async function onlyClip(agent: EngineClient, trackId: string): Promise<Clip> {
  const clips = await clipsOf(agent, trackId);
  const [clip] = clips;
  if (clips.length !== 1 || clip === undefined)
    throw new Error(`expected one clip, got ${String(clips.length)}`);
  return clip;
}

const clipEl = (page: Page, clipId: string): Locator => page.locator(`.clip[data-clip-id="${clipId}"]`);

async function boxOf(locator: Locator): Promise<{ x: number; y: number; width: number; height: number }> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("element has no bounding box (not rendered)");
  return box;
}

async function pixelsPerBeat(page: Page): Promise<number> {
  return Number(await page.getByTestId("arrangement-view").getAttribute("data-pixels-per-beat"));
}

/** Zooms with the + key (anchored at the left edge) until the arrangement shows `target` px per beat. */
async function zoomTo(page: Page, target: number): Promise<void> {
  await page.mouse.move(0, 0);
  for (let step = 0; step < 12 && (await pixelsPerBeat(page)) < target; step++)
    await page.keyboard.press("+");
  expect(await pixelsPerBeat(page)).toBe(target);
}

/** Presses on the centre of `handle`, moves by (dx, dy) in steps and releases. */
async function dragBy(page: Page, handle: Locator, dx: number, dy: number): Promise<void> {
  const box = await boxOf(handle);
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x + dx, y + dy, { steps: 8 });
  await page.mouse.up();
}

/** Selects a clip by clicking its title bar; the fade and gain handles only show on a selected clip. */
async function selectClip(element: Locator): Promise<void> {
  await expect(element.getByTestId("clip-fade-in-handle")).toHaveCount(0);
  await element.locator(".clip-title").click();
  await expect(element).toHaveAttribute("data-selected", "true");
  await expect(element.getByTestId("clip-fade-in-handle")).toBeVisible();
}

async function audioTrackWithClip(
  agent: EngineClient,
  seconds = 4,
): Promise<{ trackId: string; clip: Clip }> {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Loop" });
  const filePath = testWav(`clip-${String(seconds)}s.wav`, { seconds });
  const { clip } = await agent.call("clip.importAudio", { trackId: track.id, filePath, start: 0 });
  return { trackId: track.id, clip };
}

test.afterEach(async ({ page }) => {
  // No gesture may end with a failed command.
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-033 AC1 Import audio… on an audio track imports a WAV (project.get) and draws a non-empty waveform", async ({
  page,
  agent,
}) => {
  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track } = await agent.call("track.create", { kind: "audio", name: "Drums" });
  const wav = testWav("drums.wav", { seconds: 4 });
  await openUi(page);

  // The action is on the audio track's context menu (not on MIDI tracks).
  await page.getByTestId(`track-header-${track.id}`).click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  const dialog = page.getByRole("dialog", { name: "Import audio" });
  await expect(dialog).toBeVisible();
  await dialog.getByLabel("Audio file path").fill(wav);
  await dialog.getByRole("button", { name: "Import" }).click();
  await expect(dialog).toHaveCount(0);

  // The engine has the clip: 4 s at 120 BPM = 8 beats, at the song start, stored in the project's audio/.
  await expect.poll(async () => (await clipsOf(agent, track.id)).length).toBe(1);
  const clip = await onlyClip(agent, track.id);
  expect(clip).toMatchObject({
    kind: "audio",
    trackId: track.id,
    start: 0,
    gainDb: 0,
    fadeIn: 0,
    fadeOut: 0,
  });
  expect(clip.length).toBeCloseTo(8, 6);
  expect(clip.audioFile).toMatch(/^audio\/[0-9a-f]{64}\.wav$/);

  // The waveform is drawn from clip.getPeaks: one path per channel, with the file's peak level (0.8 left).
  const element = clipEl(page, clip.id);
  await expect(element).toHaveAttribute("data-clip-kind", "audio");
  const waveform = element.getByTestId("clip-waveform");
  await expect(waveform).toBeVisible();
  await expect(waveform).toHaveAttribute("data-channels", "2");
  const ppb = Number(await waveform.getAttribute("data-points-per-beat"));
  // At least one point per pixel at the current zoom (16 px/beat by default).
  expect(ppb).toBeGreaterThanOrEqual(await pixelsPerBeat(page));
  expect(Number(await waveform.getAttribute("data-points"))).toBe(Math.ceil(8 * ppb));
  expect(Number(await waveform.getAttribute("data-peak"))).toBeCloseTo(0.8, 2);
  const paths = waveform.locator("path");
  await expect(paths).toHaveCount(2);
  for (const d of await paths.evaluateAll((list) => list.map((path) => path.getAttribute("d") ?? ""))) {
    // A closed envelope with 2 vertices per point.
    expect(d.split("L").length).toBeGreaterThan(8 * ppb);
  }
  // It is really painted: the drawn envelope covers most of the clip body width and height.
  const clipBox = await boxOf(element);
  const drawn = await boxOf(paths.first());
  expect(drawn.width).toBeGreaterThan(clipBox.width * 0.9);
  expect(drawn.height).toBeGreaterThan(5);
  // Same numbers as an agent gets from the engine.
  const peaks = await agent.call("clip.getPeaks", { clipId: clip.id, pointsPerBeat: ppb });
  expect(Math.max(...(peaks.channels[0]?.max ?? []))).toBeCloseTo(0.8, 2);

  await zoomTo(page, 64);
  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, "T-033-imported-waveform.png");
  await element.screenshot({ path });
  await test.info().attach("T-033 imported waveform", { path, contentType: "image/png" });
});

test("T-033 AC1 the import dialog: Cancel and Escape import nothing, a bad path reports the engine error", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Vox" });
  const { track: midi } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  await openUi(page);
  const header = page.getByTestId(`track-header-${track.id}`);
  const dialog = page.getByRole("dialog", { name: "Import audio" });

  // MIDI tracks have no import action.
  await page.getByTestId(`track-header-${midi.id}`).click({ button: "right" });
  await expect(page.getByRole("menu", { name: "Track" })).toBeVisible();
  await expect(page.getByRole("menuitem", { name: "Import audio…" })).toHaveCount(0);
  await page.keyboard.press("Escape");

  await header.click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  await expect(dialog.getByRole("button", { name: "Import" })).toBeDisabled();
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(dialog).toHaveCount(0);

  await header.click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  await dialog.getByLabel("Audio file path").fill("/nonexistent/x.wav");
  await page.keyboard.press("Escape");
  await expect(dialog).toHaveCount(0);
  expect(await clipsOf(agent, track.id)).toEqual([]);

  await header.click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  // Nothing was imported yet, so the field starts empty; Enter submits.
  await expect(dialog.getByLabel("Audio file path")).toHaveValue("");
  await dialog.getByLabel("Audio file path").fill(join(wavDir, "missing.wav"));
  await page.keyboard.press("Enter");
  await expect(page.locator(".statusbar-error")).toContainText("Could not import audio");
  expect(await clipsOf(agent, track.id)).toEqual([]);
  // Clear the expected error so the afterEach check holds: a successful import clears it.
  const wav = testWav("vox.wav", { seconds: 1, channels: 1 });
  await header.click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  // The last submitted path is offered again.
  await expect(dialog.getByLabel("Audio file path")).toHaveValue(join(wavDir, "missing.wav"));
  await dialog.getByLabel("Audio file path").fill(wav);
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await clipsOf(agent, track.id)).length).toBe(1);
  await expect(
    clipEl(page, (await onlyClip(agent, track.id)).id).getByTestId("clip-waveform"),
  ).toHaveAttribute("data-channels", "1");
  // A second import goes right after the first clip instead of overlapping it.
  await header.click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await clipsOf(agent, track.id)).map((clip) => clip.start)).toEqual([0, 2]);
});

test("T-033 waveform resolution follows the zoom and stays within 65536 points per clip.getPeaks call", async ({
  page,
  agent,
}) => {
  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track } = await agent.call("track.create", { kind: "audio", name: "Long" });
  // 160 s at 120 BPM = 320 beats: at 256 px/beat one point per pixel would be 81920 points, too many.
  const longWav = testWav("long.wav", { seconds: 160, sampleRate: 8000, channels: 1 });
  const { clip } = await agent.call("clip.importAudio", { trackId: track.id, filePath: longWav, start: 0 });
  await openUi(page);
  const waveform = clipEl(page, clip.id).getByTestId("clip-waveform");
  await expect(waveform).toHaveAttribute("data-points-per-beat", "16");
  await zoomTo(page, 64);
  await expect(waveform).toHaveAttribute("data-points-per-beat", "64");
  await zoomTo(page, 256);
  await expect(waveform).toHaveAttribute("data-points-per-beat", "128");
  expect(Number(await waveform.getAttribute("data-points"))).toBe(320 * 128);
  expect(Number(await waveform.getAttribute("data-points"))).toBeLessThanOrEqual(65536);
});

test("T-033 AC2 dragging the fade-in handle sets fadeIn in project.get (one clip.setFades, one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clip } = await audioTrackWithClip(agent);
  await openUi(page);
  await zoomTo(page, 64);
  const element = clipEl(page, clip.id);
  await expect(element.getByTestId("clip-waveform")).toBeVisible();
  await expect(element.getByTestId("clip-fades")).toHaveCount(0);
  await selectClip(element);
  const before = await project(agent);

  await dragBy(page, element.getByTestId("clip-fade-in-handle"), 2 * 64, 0);

  await expect.poll(async () => (await onlyClip(agent, trackId)).fadeIn).toBeCloseTo(2, 6);
  const after = await onlyClip(agent, trackId);
  expect(after).toMatchObject({ start: clip.start, length: clip.length, fadeOut: 0, gainDb: 0 });
  // The fade curve is drawn, and the handle sits at the fade's end.
  await expect(element.getByTestId("clip-fade-in-curve")).toHaveAttribute("d", "M0 1L2 0");
  const handle = await boxOf(element.getByTestId("clip-fade-in-handle"));
  const clipBox = await boxOf(element);
  expect(handle.x + handle.width / 2 - clipBox.x).toBeCloseTo(2 * 64, -1);

  const undone = await agent.call("edit.undo", {});
  expect(undone.description).toBe("clip.setFades");
  expect(await project(agent)).toEqual(before);
});

test("T-033 the fade-out and gain handles set fadeOut and gainDb (one undo step each); double-click resets the gain", async ({
  page,
  agent,
}) => {
  const { trackId, clip } = await audioTrackWithClip(agent);
  await openUi(page);
  await zoomTo(page, 64);
  const element = clipEl(page, clip.id);
  const waveform = element.getByTestId("clip-waveform");
  await expect(waveform).toBeVisible();
  const peakBefore = Number(await waveform.getAttribute("data-peak"));
  await selectClip(element);

  // Fade-out: drag left by 1 beat.
  const beforeFadeOut = await project(agent);
  await dragBy(page, element.getByTestId("clip-fade-out-handle"), -64, 0);
  await expect.poll(async () => (await onlyClip(agent, trackId)).fadeOut).toBeCloseTo(1, 6);
  await expect(element.getByTestId("clip-fade-out-curve")).toHaveAttribute("d", "M7 0L8 1");
  // A fade cannot go past the other one: dragging the fade-in far right stops at length - fadeOut.
  await dragBy(page, element.getByTestId("clip-fade-in-handle"), 10 * 64, 0);
  await expect.poll(async () => (await onlyClip(agent, trackId)).fadeIn).toBeCloseTo(7, 6);
  await agent.call("edit.undo", {});
  expect((await agent.call("edit.undo", {})).description).toBe("clip.setFades");
  expect(await project(agent)).toEqual(beforeFadeOut);

  // Gain: 12 px down at 0.5 dB/px = -6 dB, as one clip.setGain; the waveform is refetched at the new gain.
  const beforeGain = await project(agent);
  await dragBy(page, element.getByTestId("clip-gain-handle"), 0, 12);
  await expect.poll(async () => (await onlyClip(agent, trackId)).gainDb).toBeCloseTo(-6, 6);
  await expect
    .poll(async () => Number(await waveform.getAttribute("data-peak")))
    .toBeCloseTo(peakBefore * 10 ** (-6 / 20), 2);
  const undone = await agent.call("edit.undo", {});
  expect(undone.description).toBe("clip.setGain");
  expect(await project(agent)).toEqual(beforeGain);

  // Double-click resets to 0 dB.
  await agent.call("clip.setGain", { clipId: clip.id, gainDb: 3 });
  await expect(element.getByTestId("clip-audio")).toHaveAttribute("data-gain-db", "3");
  await element.getByTestId("clip-gain-handle").dblclick();
  await expect.poll(async () => (await onlyClip(agent, trackId)).gainDb).toBe(0);

  // Handle presses do not move or select the clip.
  expect((await onlyClip(agent, trackId)).start).toBe(clip.start);
});

test("T-165 a handle that disappears during its drag ends it, and the clip follows the engine again", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Loop" });
  const { clip } = await agent.call("clip.importAudio", {
    trackId: track.id,
    filePath: testWav("short.wav", { seconds: 2 }),
    start: 0,
  });
  await openUi(page);
  await zoomTo(page, 64);
  const element = clipEl(page, clip.id);
  await element.locator(".clip-title").click();
  const body = element.getByTestId("clip-audio");
  const handle = element.getByTestId("clip-gain-handle");
  const { x, y, width, height } = await boxOf(handle);
  await page.mouse.move(x + width / 2, y + height / 2);
  await page.mouse.down();
  await page.mouse.move(x + width / 2, y + height / 2 + 12, { steps: 4 });
  await expect.poll(async () => (await onlyClip(agent, track.id)).gainDb ?? 0).toBeLessThan(-3);

  // The agent makes the clip too narrow for its handles.
  await agent.call("clip.resize", { clipId: clip.id, length: 0.25 });
  await expect(handle).toHaveCount(0);
  await page.mouse.up();
  const { gainDb } = await onlyClip(agent, track.id);
  await expect(body).toHaveAttribute("data-gain-db", String(gainDb));
  await agent.call("clip.setGain", { clipId: clip.id, gainDb: 3 });
  await expect(body).toHaveAttribute("data-gain-db", "3");
  await agent.call("clip.resize", { clipId: clip.id, length: 4 });
  await expect(handle).toBeVisible();
  await expect(element.locator(".clip-gain-label")).toHaveCount(0);
});

for (const [shorter, length, otherFade] of [
  ["too narrow for its handles", 0.25, 0],
  ["too narrow for its handles, with a fade at the other end", 0.25, 1],
  ["shorter than the fade", 1, 0],
  ["shorter than the fades together", 1, 1],
] as const) {
  test(`T-165 a clip that becomes ${shorter} during a fade drag ends it without an error`, async ({
    page,
    agent,
  }) => {
    // The engine's answers to the "end" of a gesture.
    const ends = new Set<unknown>();
    const answers: { error?: unknown }[] = [];
    page.on("websocket", (socket) => {
      socket.on("framesent", ({ payload }) => {
        const { id, method, params } = JSON.parse(String(payload)) as {
          id: unknown;
          method: string;
          params: { gesture?: { phase: string } };
        };
        if (method === "clip.setFades" && params.gesture?.phase === "end") ends.add(id);
      });
      socket.on("framereceived", ({ payload }) => {
        const message = JSON.parse(String(payload)) as { id?: unknown; error?: unknown };
        if (message.id !== undefined && ends.has(message.id)) answers.push(message);
      });
    });
    const { trackId, clip } = await audioTrackWithClip(agent, 2);
    if (otherFade > 0) await agent.call("clip.setFades", { clipId: clip.id, fadeOut: otherFade });
    await openUi(page);
    await zoomTo(page, 64);
    const element = clipEl(page, clip.id);
    await selectClip(element);
    const body = element.getByTestId("clip-audio");
    const { x, y, width, height } = await boxOf(element.getByTestId("clip-fade-in-handle"));
    await page.mouse.move(x + width / 2, y + height / 2);
    await page.mouse.down();
    await page.mouse.move(x + width / 2 + 2 * 64, y + height / 2, { steps: 4 });
    await expect.poll(async () => (await onlyClip(agent, trackId)).fadeIn).toBeCloseTo(2, 6);

    await agent.call("clip.resize", { clipId: clip.id, length });
    const resized = await onlyClip(agent, trackId);
    await expect(element).toHaveAttribute("data-length", String(length));
    await page.mouse.up();
    await expect.poll(() => answers.length).toBe(1);
    expect(answers[0]?.error).toBeUndefined();
    await expect(page.locator(".statusbar-error")).toHaveCount(0);
    // The engine has shortened the fades to fit, and the end of the drag changes nothing more.
    expect(await onlyClip(agent, trackId)).toEqual(resized);
    expect((await agent.call("edit.getHistory", {})).undoDescription).toBe("clip.resize");
    await expect(body).toHaveAttribute("data-fade-in", String(resized.fadeIn));

    // The clip follows the engine again.
    await agent.call("clip.setFades", { clipId: clip.id, fadeIn: 0.1 });
    await expect(body).toHaveAttribute("data-fade-in", "0.1");
  });
}

test("T-033 AC3 screenshot of audio and MIDI clips side by side", async ({ browser, agent }) => {
  const viewport = { width: 1280, height: 720 };
  const context = await browser.newContext({ viewport });
  const page = await context.newPage();

  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track: drums } = await agent.call("track.create", { kind: "audio", name: "Drum loop" });
  const loop = testWav("loop.wav", { seconds: 4, frequency: 110 });
  const { clip: first } = await agent.call("clip.importAudio", {
    trackId: drums.id,
    filePath: loop,
    start: 0,
  });
  const { clip: second } = await agent.call("clip.importAudio", {
    trackId: drums.id,
    filePath: loop,
    start: 8,
  });
  await agent.call("clip.setFades", { clipId: second.id, fadeIn: 2, fadeOut: 3 });
  await agent.call("clip.setGain", { clipId: second.id, gainDb: -6 });
  await agent.call("clip.update", { clipId: first.id, name: "Drum loop" });
  await agent.call("clip.update", { clipId: second.id, name: "Drum loop (faded, -6 dB)" });
  const { track: vox } = await agent.call("track.create", { kind: "audio", name: "Vox" });
  const voxWav = testWav("vox-mono.wav", { seconds: 6, channels: 1, frequency: 330 });
  await agent.call("clip.importAudio", { trackId: vox.id, filePath: voxWav, start: 4 });
  const { track: keys } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { clip: chords } = await agent.call("clip.createMidi", {
    trackId: keys.id,
    start: 0,
    length: 16,
    name: "Chords",
  });
  await agent.call("notes.add", {
    clipId: chords.id,
    notes: [
      [57, 60, 64],
      [53, 57, 60],
      [55, 60, 64],
      [55, 59, 62],
    ].flatMap((chord, bar) => chord.map((pitch) => ({ pitch, start: bar * 4, length: 3.5, velocity: 100 }))),
  });

  await openUi(page);
  await zoomTo(page, 32);
  for (const id of [first.id, second.id]) {
    await expect(clipEl(page, id).getByTestId("clip-waveform")).toHaveAttribute("data-points-per-beat", "32");
  }
  await expect(page.getByTestId("clip-notes")).toHaveAttribute("data-note-count", "12");
  // The faded clip is selected, so its fade and gain handles show.
  await selectClip(clipEl(page, second.id));

  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, "T-033-audio-and-midi-1280x720.png");
  await page.locator(".statusbar-engine-url").evaluate((element) => {
    element.textContent = "ws://127.0.0.1:PORT"; // the engine port is random; keep the image reproducible
  });
  await page.mouse.move(0, viewport.height - 1);
  await page.screenshot({ path });
  if (process.env.VIBE_UPDATE_SCREENSHOTS === "1") {
    mkdirSync(reportDir, { recursive: true });
    copyFileSync(path, resolve(reportDir, "audio-and-midi-1280x720.png"));
  }
  await test.info().attach("T-033 audio and MIDI clips 1280x720", { path, contentType: "image/png" });
  await context.close();
});

test("T-119 a project with looped clips is shown without errors", async ({ page, agent }) => {
  const audioId = (await agent.call("track.create", { kind: "audio" })).track.id;
  const midiId = (await agent.call("track.create", { kind: "midi" })).track.id;
  const { clip: audio } = await agent.call("clip.importAudio", {
    trackId: audioId,
    filePath: testWav("loop.wav", { seconds: 2 }),
    start: 0,
  });
  const { clip: midi } = await agent.call("clip.createMidi", { trackId: midiId, start: 0, length: 4 });
  await agent.call("notes.add", {
    clipId: midi.id,
    notes: [
      { pitch: 60, start: 0, length: 1 },
      { pitch: 67, start: 2, length: 1 },
    ],
  });
  await openUi(page);
  const bodies = page.locator("[data-clip-id]");
  await expect(bodies).toHaveCount(2);
  await expect(page.getByTestId("clip-waveform")).toHaveCount(1);
  const problems: string[] = [];
  page.on("pageerror", (error) => problems.push(error.message));

  for (const clip of [audio, midi]) {
    await agent.call("clip.setLoop", { clipId: clip.id, enabled: true });
    await agent.call("clip.resize", { clipId: clip.id, length: 16 });
  }
  // Both clips have their new length.
  for (const clip of [audio, midi]) {
    const box = page.locator(`[data-clip-id="${clip.id}"]`);
    await expect(box).toBeVisible();
    await expect.poll(async () => (await box.boundingBox())?.width ?? 0).toBeGreaterThan(3 * 4 * 8);
  }
  await expect(page.getByTestId("clip-waveform")).toHaveCount(1); // in every repeat: T-219, loopedClips.spec.ts
  await expect(page.getByRole("alert")).toHaveCount(0);
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: join(screenshotDir, "t119-looped-clips.png") });

  // Switched off, there still is a waveform.
  await agent.call("clip.setLoop", { clipId: audio.id, enabled: false });
  await expect(page.getByTestId("clip-waveform")).toHaveCount(1);
  expect(problems).toEqual([]);
});

test("T-132 a warped clip keeps its length in beats and its waveform when the tempo changes", async ({
  page,
  agent,
}) => {
  // 2 s = 4 beats at 120 BPM, a burst every half beat.
  const { trackId, clip } = await audioTrackWithClip(agent, 2);
  await openUi(page);
  const element = clipEl(page, clip.id);
  await expect(element.getByTestId("clip-waveform")).toHaveCount(1);
  const widthAt120 = (await boxOf(element)).width;

  await agent.call("clip.setWarp", { clipId: clip.id, enabled: true, sourceBpm: 120 });
  await agent.call("transport.setTempo", { tempoBpm: 90 });
  const warped = await onlyClip(agent, trackId);
  expect(warped.length).toBeCloseTo(4, 6);
  expect(warped.warp).toMatchObject({ sourceBpm: 120 });
  await expect(element.getByTestId("clip-waveform")).toHaveCount(1);
  await expect.poll(async () => (await boxOf(element)).width).toBeCloseTo(widthAt120, 0);

  // Another source tempo makes the clip longer; the waveform is drawn over all of it.
  await agent.call("clip.setWarp", { clipId: clip.id, enabled: true, sourceBpm: 240 });
  await expect.poll(async () => (await boxOf(element)).width).toBeGreaterThan(widthAt120 * 1.9);
  await expect
    .poll(async () => (await boxOf(element.getByTestId("clip-waveform"))).width)
    .toBeGreaterThan(widthAt120 * 1.9);
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: join(screenshotDir, "t132-warped-clip.png") });

  await agent.call("clip.setWarp", { clipId: clip.id, enabled: false });
  await expect.poll(async () => (await boxOf(element)).width).toBeLessThan(widthAt120);
  await expect(element.getByTestId("clip-waveform")).toHaveCount(1);
});

test("T-132 a clip shows that its audio is being stretched, and that stretching failed", async ({
  page,
  agent,
}) => {
  test.slow();
  // Long enough to be seen while it is stretched (several seconds).
  const { trackId, clip } = await audioTrackWithClip(agent, 40);
  await openUi(page);
  const element = clipEl(page, clip.id);
  const sign = element.getByTestId("clip-warp-sign");
  await expect(element.getByTestId("clip-waveform")).toHaveCount(1);
  await expect(sign).toHaveCount(0);

  await agent.call("clip.setWarp", { clipId: clip.id, enabled: true, sourceBpm: 100 });
  await expect(sign).toHaveText("Stretching\u2026");
  await expect(sign).toHaveAttribute("title", /being stretched/);
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: join(screenshotDir, "t132-stretching.png") });
  // It goes away without any command.
  await expect(sign).toHaveCount(0, { timeout: 25_000 });
  expect((await onlyClip(agent, trackId)).warp).toEqual({ sourceBpm: 100, state: "ready" });

  // The stretch for another tempo fails, because the clip's file cannot be read. The file is replaced, not changed: the
  // engine has it open.
  const folder = join(wavDir, "warp.vibe");
  await agent.call("project.save", { path: folder });
  const audioFile = join(folder, clip.audioFile ?? "");
  const backup = join(wavDir, "backup.wav");
  const broken = join(wavDir, "broken.wav");
  copyFileSync(audioFile, backup);
  writeFileSync(broken, "not audio");
  renameSync(broken, audioFile);
  await agent.call("transport.setTempo", { tempoBpm: 121 });
  await expect(sign).toHaveText("\u26A0 Warp failed");
  await expect(sign).toHaveAttribute("title", /Warp failed: Cannot read .*shifted pitch/);
  await page.screenshot({ path: join(screenshotDir, "t132-warp-failed.png") });

  // The same call again tries again.
  renameSync(backup, audioFile);
  await agent.call("clip.setWarp", { clipId: clip.id, enabled: true, sourceBpm: 100 });
  await expect(sign).toHaveText("Stretching\u2026");
  await expect(sign).toHaveCount(0, { timeout: 25_000 });
});
