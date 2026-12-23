// T-027: read-only arrangement view (ruler in bars.beats, lanes with clips and note previews, zoom, scroll).
import { copyFileSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");
// Committed copy linked from docs/reports/T-027.md; refreshed only with VIBE_UPDATE_SCREENSHOTS=1 (ADR-024).
const reportDir = resolve(uiDir, "..", "docs", "reports", "T-027");

interface Box {
  x: number;
  y: number;
  width: number;
  height: number;
}

async function boxOf(locator: Locator): Promise<Box> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("element has no bounding box (not rendered)");
  return box;
}

const clipLocator = (page: Page, clipId: string): Locator => page.locator(`[data-clip-id="${clipId}"]`);
const rulerBar = (page: Page, bar: number): Locator => page.getByTestId(`ruler-bar-${String(bar)}`);

async function pixelsPerBeat(page: Page): Promise<number> {
  return Number(await page.getByTestId("arrangement-view").getAttribute("data-pixels-per-beat"));
}

async function midiTrackWithClip(
  agent: EngineClient,
  start: number,
  length: number,
): Promise<{ trackId: string; clipId: string }> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start, length, name: "Chords" });
  return { trackId: track.id, clipId: clip.id };
}

test("T-027 AC1 a clip created via RPC at beat 4 appears within 500 ms with its left edge at bar 2 (4/4)", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  await openUi(page);
  await expect(page.getByRole("listitem", { name: "Keys" })).toBeVisible();

  const started = performance.now();
  const { clip } = await agent.call("clip.createMidi", {
    trackId: track.id,
    start: 4,
    length: 4,
    name: "Verse",
  });
  const element = clipLocator(page, clip.id);
  await expect(element).toBeVisible({ timeout: 500 });
  const elapsedMs = performance.now() - started;
  console.log(`T-027 AC1: clip visible ${elapsedMs.toFixed(1)} ms after clip.createMidi was sent`);
  test.info().annotations.push({ type: "AC1 latency", description: `${elapsedMs.toFixed(1)} ms` });
  expect(elapsedMs).toBeLessThan(500);

  await expect(element).toHaveAttribute("data-start", "4");
  await expect(element).toHaveAttribute("data-length", "4");
  await expect(element).toContainText("Verse");
  // The clip sits in its own track's lane.
  await expect(page.getByTestId(`lane-${track.id}`).locator(`[data-clip-id="${clip.id}"]`)).toHaveCount(1);
  await expect(page.getByTestId("ruler")).toHaveAttribute("data-time-signature", "4/4");
  await expect(rulerBar(page, 2)).toHaveText("2");
  await expect(rulerBar(page, 2)).toHaveAttribute("data-beat", "4");

  const clipBox = await boxOf(element);
  const bar2 = await boxOf(rulerBar(page, 2));
  const bar1 = await boxOf(rulerBar(page, 1));
  const lane = await boxOf(page.getByTestId(`lane-${track.id}`));
  const zoom = await pixelsPerBeat(page);
  expect(
    Math.abs(clipBox.x - bar2.x),
    `clip x ${String(clipBox.x)} vs bar 2 x ${String(bar2.x)}`,
  ).toBeLessThanOrEqual(1);
  // Bar 2 is one 4/4 bar (4 beats) right of bar 1, which is the lane's left edge (song start).
  expect(Math.abs(bar1.x - lane.x)).toBeLessThanOrEqual(1);
  expect(Math.abs(bar2.x - (lane.x + 4 * zoom))).toBeLessThanOrEqual(1);
  expect(Math.abs(clipBox.width - 4 * zoom)).toBeLessThanOrEqual(1);
});

test("T-027 AC2 zooming in doubles the clip width and keeps the bar under the mouse fixed", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 8, 4);
  await openUi(page);
  const clip = clipLocator(page, clipId);
  await expect(clip).toBeVisible();
  const lane = await boxOf(page.getByTestId(`lane-${trackId}`));

  const widthBefore = (await boxOf(clip)).width;
  const bar3Before = await boxOf(rulerBar(page, 3));
  const mouseY = lane.y + lane.height / 2;
  await page.mouse.move(bar3Before.x, mouseY);

  // Ctrl+wheel up by one notch zooms in by a factor of two around the mouse.
  const zoomBefore = await pixelsPerBeat(page);
  await page.keyboard.down("Control");
  await page.mouse.wheel(0, -100);
  await page.keyboard.up("Control");
  await expect.poll(() => pixelsPerBeat(page)).toBe(zoomBefore * 2);
  await expect.poll(async () => (await boxOf(clip)).width).toBeCloseTo(widthBefore * 2, 0);
  expect(Math.abs((await boxOf(clip)).width - widthBefore * 2)).toBeLessThanOrEqual(1);
  await expect
    .poll(async () => Math.abs((await boxOf(rulerBar(page, 3))).x - bar3Before.x))
    .toBeLessThanOrEqual(1);
  // The clip starts at bar 3, so it stays under the mouse too.
  expect(Math.abs((await boxOf(clip)).x - bar3Before.x)).toBeLessThanOrEqual(1);

  // The + key zooms in once more around the mouse, - zooms back out.
  await page.keyboard.type("+");
  await expect.poll(async () => (await boxOf(clip)).width).toBeCloseTo(widthBefore * 4, 0);
  await expect
    .poll(async () => Math.abs((await boxOf(rulerBar(page, 3))).x - bar3Before.x))
    .toBeLessThanOrEqual(1);
  await page.keyboard.type("-");
  await expect.poll(async () => (await boxOf(clip)).width).toBeCloseTo(widthBefore * 2, 0);
  await expect
    .poll(async () => Math.abs((await boxOf(rulerBar(page, 3))).x - bar3Before.x))
    .toBeLessThanOrEqual(1);

  // Ctrl+wheel down zooms out by the same factor.
  await page.keyboard.down("Control");
  await page.mouse.wheel(0, 100);
  await page.keyboard.up("Control");
  await expect.poll(async () => (await boxOf(clip)).width).toBeCloseTo(widthBefore, 0);
  expect(Math.abs((await boxOf(rulerBar(page, 3))).x - bar3Before.x)).toBeLessThanOrEqual(1);
});

test("T-027 AC3 changing the time signature to 3/4 via RPC relabels the ruler (bar 2 at beat 3)", async ({
  page,
  agent,
}) => {
  const { trackId } = await midiTrackWithClip(agent, 3, 3);
  await openUi(page);
  await expect(rulerBar(page, 2)).toHaveAttribute("data-beat", "4");

  await agent.call("transport.setTimeSignature", { numerator: 3, denominator: 4 });
  await expect(page.getByTestId("ruler")).toHaveAttribute("data-time-signature", "3/4");
  await expect(page.getByRole("group", { name: "Transport" }).getByLabel("Time signature")).toHaveValue(
    "3/4",
  );
  await expect(rulerBar(page, 2)).toHaveText("2");
  await expect(rulerBar(page, 2)).toHaveAttribute("data-beat", "3");
  await expect(rulerBar(page, 3)).toHaveAttribute("data-beat", "6");

  const zoom = await pixelsPerBeat(page);
  const lane = await boxOf(page.getByTestId(`lane-${trackId}`));
  const bar2 = await boxOf(rulerBar(page, 2));
  expect(Math.abs(bar2.x - (lane.x + 3 * zoom))).toBeLessThanOrEqual(1);
  // The clip at beat 3 now starts exactly at bar 2.
  const clip = await boxOf(page.getByTestId(`lane-${trackId}`).getByTestId("clip"));
  expect(Math.abs(clip.x - bar2.x)).toBeLessThanOrEqual(1);

  // Undo restores 4/4 and the original labels.
  await agent.call("edit.undo", {});
  await expect(rulerBar(page, 2)).toHaveAttribute("data-beat", "4");
});

test("T-027 MIDI clips show a note preview from notes.list that follows note edits", async ({
  page,
  agent,
}) => {
  const { clipId } = await midiTrackWithClip(agent, 0, 4);
  await agent.call("notes.add", {
    clipId,
    notes: [
      { pitch: 60, start: 0, length: 1 },
      { pitch: 64, start: 1, length: 1 },
    ],
  });
  await openUi(page);
  const preview = clipLocator(page, clipId).getByTestId("clip-notes");
  await expect(preview).toHaveAttribute("data-note-count", "2");

  // A changed notesHash makes the view fetch the notes again.
  await agent.call("notes.add", { clipId, notes: [{ pitch: 67, start: 2, length: 2 }] });
  await expect(preview).toHaveAttribute("data-note-count", "3");
  await agent.call("edit.undo", {});
  await expect(preview).toHaveAttribute("data-note-count", "2");

  // Clip colour comes from the project (Clip.color).
  await agent.call("clip.update", { clipId, color: "#3FA9F5" });
  await expect(clipLocator(page, clipId).locator(".clip-title")).toHaveCSS(
    "background-color",
    "rgb(63, 169, 245)",
  );
});

/** A 1 s mono 16-bit silent WAV file. */
function silentWav(path: string, sampleRate = 48_000): void {
  const samples = sampleRate;
  const header = Buffer.alloc(44);
  header.write("RIFF", 0);
  header.writeUInt32LE(36 + samples * 2, 4);
  header.write("WAVEfmt ", 8);
  header.writeUInt32LE(16, 16);
  header.writeUInt16LE(1, 20); // PCM
  header.writeUInt16LE(1, 22); // mono
  header.writeUInt32LE(sampleRate, 24);
  header.writeUInt32LE(sampleRate * 2, 28);
  header.writeUInt16LE(2, 32);
  header.writeUInt16LE(16, 34);
  header.write("data", 36);
  header.writeUInt32LE(samples * 2, 40);
  writeFileSync(path, Buffer.concat([header, Buffer.alloc(samples * 2)]));
}

test("T-027 audio clips are drawn with a placeholder", async ({ page, agent }) => {
  const folder = mkdtempSync(join(tmpdir(), "vibe-t027-"));
  try {
    const file = join(folder, "silence.wav");
    silentWav(file);
    const { track } = await agent.call("track.create", { kind: "audio", name: "Vox" });
    const { clip } = await agent.call("clip.importAudio", { trackId: track.id, filePath: file, start: 4 });
    await openUi(page);
    const element = clipLocator(page, clip.id);
    await expect(element).toHaveAttribute("data-clip-kind", "audio");
    await expect(element.locator(".clip-audio-placeholder")).toBeVisible();
    // 1 s at 120 BPM = 2 beats.
    expect(Math.abs((await boxOf(element)).width - 2 * (await pixelsPerBeat(page)))).toBeLessThanOrEqual(1);
  } finally {
    rmSync(folder, { recursive: true, force: true });
  }
});

test("T-027 horizontal and vertical scroll keep ruler, lanes and track headers aligned", async ({
  page,
  agent,
}) => {
  const trackIds: string[] = [];
  for (let i = 0; i < 14; i++) {
    const { track } = await agent.call("track.create", {
      kind: "midi",
      name: `Part ${String.fromCharCode(65 + i)}`,
    });
    trackIds.push(track.id);
  }
  const lastTrack = trackIds[trackIds.length - 1] as string;
  const { clip } = await agent.call("clip.createMidi", { trackId: lastTrack, start: 64, length: 8 });
  await openUi(page);
  const view = page.getByTestId("arrangement-view");
  const viewBox = await boxOf(view);
  const rulerBefore = await boxOf(page.getByTestId("ruler"));

  // Vertical: the ruler stays on top, the last track's header stays in its row.
  await view.evaluate((el) => {
    el.scrollTop = el.scrollHeight;
  });
  const lastRow = page.getByRole("listitem", { name: "Part N" });
  await expect(lastRow).toBeInViewport();
  expect((await boxOf(page.getByTestId("ruler"))).y).toBeCloseTo(rulerBefore.y, 0);
  const lane = await boxOf(page.getByTestId(`lane-${lastTrack}`));
  const header = await boxOf(lastRow.locator(".track-header"));
  expect(header.y).toBeCloseTo(lane.y, 0);

  // Horizontal: lanes, clips and ruler move together; the header column stays at the right edge.
  const zoom = await pixelsPerBeat(page);
  const clipBefore = await boxOf(clipLocator(page, clip.id));
  const headerRightBefore = header.x + header.width;
  await view.evaluate((el) => {
    el.scrollLeft = 300;
  });
  await expect
    .poll(async () => (await boxOf(clipLocator(page, clip.id))).x)
    .toBeCloseTo(clipBefore.x - 300, 0);
  const headerAfter = await boxOf(lastRow.locator(".track-header"));
  expect(headerAfter.x + headerAfter.width).toBeCloseTo(headerRightBefore, 0);
  expect(headerRightBefore).toBeLessThanOrEqual(viewBox.x + viewBox.width + 0.5);
  // Bar 17 = beat 64 in 4/4: the ruler mark is still exactly above the clip's left edge.
  const bar17 = await boxOf(rulerBar(page, 17));
  expect(Math.abs(bar17.x - (clipBefore.x - 300))).toBeLessThanOrEqual(1);
  expect(Math.abs(bar17.x - (lane.x - 300 + 64 * zoom))).toBeLessThanOrEqual(1);
});

test("T-027 zooming in and out before React renders does not freeze the ruler on later scrolls", async ({
  page,
  agent,
}) => {
  const { trackId } = await midiTrackWithClip(agent, 128, 8);
  await openUi(page);
  const view = page.getByTestId("arrangement-view");
  await expect(page.locator(`[data-testid="lane-${trackId}"] [data-clip-id]`)).toHaveCount(1);
  const zoom = await pixelsPerBeat(page);

  // Two Ctrl+wheel steps that cancel out, dispatched in one task so React renders only once, with
  // pixelsPerBeat unchanged.
  await view.evaluate((el) => {
    const box = el.getBoundingClientRect();
    const init = {
      ctrlKey: true,
      clientX: box.left + 200,
      clientY: box.top + 50,
      bubbles: true,
      cancelable: true,
    };
    el.dispatchEvent(new WheelEvent("wheel", { ...init, deltaY: -100 }));
    el.dispatchEvent(new WheelEvent("wheel", { ...init, deltaY: 100 }));
  });
  expect(await pixelsPerBeat(page)).toBe(zoom);

  // A later scroll must still update the ruler: at 1213 px the first visible bar is 19 (4/4, beat 72).
  await view.evaluate((el) => {
    el.scrollLeft = 1213;
  });
  const firstVisibleBar = Math.floor(1213 / (4 * zoom)) + 1;
  await expect(rulerBar(page, firstVisibleBar + 1)).toBeVisible();
  await expect(rulerBar(page, 1)).toHaveCount(0);
  const lane = await boxOf(page.getByTestId(`lane-${trackId}`));
  const mark = await boxOf(rulerBar(page, firstVisibleBar + 1));
  expect(Math.abs(mark.x - (lane.x + firstVisibleBar * 4 * zoom))).toBeLessThanOrEqual(1);
});

const drumPattern = [36, 42, 38, 42];
const arpeggio = [0, 4, 7, 12, 7, 4];

test("T-027 AC4 screenshot of a 4-track arrangement with MIDI clips", async ({ browser, agent }) => {
  const viewport = { width: 1280, height: 800 };
  const context = await browser.newContext({ viewport, deviceScaleFactor: 1 });
  const page = await context.newPage();

  const tracks = [
    {
      name: "Drums",
      color: "#FF9F43",
      clips: [
        { start: 0, length: 16 },
        { start: 16, length: 16 },
      ],
    },
    {
      name: "Bass",
      color: "#4FC3D9",
      clips: [
        { start: 0, length: 8 },
        { start: 8, length: 8 },
        { start: 24, length: 8 },
      ],
    },
    {
      name: "Chords",
      color: "#8C9EFF",
      clips: [
        { start: 4, length: 12 },
        { start: 20, length: 12 },
      ],
    },
    {
      name: "Lead Synth",
      color: "#E57FD8",
      clips: [
        { start: 8, length: 8 },
        { start: 24, length: 8 },
      ],
    },
  ];
  for (const [t, spec] of tracks.entries()) {
    const { track } = await agent.call("track.create", { kind: "midi", name: spec.name });
    for (const [c, range] of spec.clips.entries()) {
      const { clip } = await agent.call("clip.createMidi", {
        trackId: track.id,
        ...range,
        name: `${spec.name} ${String(c + 1)}`,
      });
      await agent.call("clip.update", { clipId: clip.id, color: spec.color });
      // Deterministic note patterns: drums on every eighth, other tracks arpeggios.
      const notes = [];
      for (let beat = 0; beat < range.length; beat += t === 0 ? 0.5 : 1) {
        const step = Math.round(beat * 2);
        const pitch = t === 0 ? (drumPattern[step % 4] ?? 36) : 48 + t * 7 + (arpeggio[step % 6] ?? 0);
        notes.push({ pitch, start: beat, length: t === 0 ? 0.25 : 0.9 });
      }
      await agent.call("notes.add", { clipId: clip.id, notes });
    }
  }
  await openUi(page);
  await expect(page.getByTestId("clip")).toHaveCount(9);
  await expect(page.getByTestId("clip-notes")).toHaveCount(9);

  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, "T-027-arrangement-1280x800.png");
  await page.locator(".statusbar-engine-url").evaluate((el) => {
    el.textContent = "ws://127.0.0.1:PORT"; // the engine port is random; keep the image reproducible
  });
  await page.mouse.move(0, viewport.height - 1); // no hover highlight in the image
  await page.screenshot({ path });
  if (process.env.VIBE_UPDATE_SCREENSHOTS === "1") {
    mkdirSync(reportDir, { recursive: true });
    copyFileSync(path, resolve(reportDir, "arrangement-1280x800.png"));
  }
  await test.info().attach("T-027 arrangement 1280x800", { path, contentType: "image/png" });
  await context.close();
});
