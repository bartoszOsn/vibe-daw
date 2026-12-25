// T-219: looped clips in the arrangement show their notes or waveform in every repeat, marks where the repeats
// begin and a loop sign, and draw only the repeats in view.
import { copyFileSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { Clip } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");
// Committed copies linked from docs/reports/T-219.md; refreshed only with VIBE_UPDATE_SCREENSHOTS=1 (ADR-024).
const reportDir = resolve(uiDir, "..", "docs", "reports", "T-219");

let folder: string;
test.beforeAll(() => {
  folder = mkdtempSync(join(tmpdir(), "vibe-t219-"));
});
test.afterAll(() => {
  rmSync(folder, { recursive: true, force: true });
});
test.afterEach(async ({ page }) => {
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

/** 2 s mono (one bar at 120 BPM): a loud hit that decays on beat 0, softer ones on beats 1, 2 and 3. */
function writeBar(path: string): void {
  const rate = 48000;
  const frames = 2 * rate;
  const buffer = Buffer.alloc(44 + frames * 2);
  buffer.write("RIFF", 0, "ascii");
  buffer.writeUInt32LE(36 + frames * 2, 4);
  buffer.write("WAVEfmt ", 8, "ascii");
  buffer.writeUInt32LE(16, 16);
  buffer.writeUInt16LE(1, 20); // PCM
  buffer.writeUInt16LE(1, 22);
  buffer.writeUInt32LE(rate, 24);
  buffer.writeUInt32LE(rate * 2, 28);
  buffer.writeUInt16LE(2, 32);
  buffer.writeUInt16LE(16, 34);
  buffer.write("data", 36, "ascii");
  buffer.writeUInt32LE(frames * 2, 40);
  for (let frame = 0; frame < frames; frame++) {
    const beat = frame / (rate / 2);
    const level = (beat < 1 ? 0.9 : 0.4) * Math.exp(-5 * (beat % 1));
    buffer.writeInt16LE(
      Math.round(level * Math.sin((2 * Math.PI * 200 * frame) / rate) * 32767),
      44 + frame * 2,
    );
  }
  writeFileSync(path, buffer);
}

const clipEl = (page: Page, id: string): Locator => page.locator(`.clip[data-clip-id="${id}"]`);

/** The `data-start` values (beats from the clip start) of the elements with `testId` in a clip. */
const starts = (clip: Locator, testId: string): Promise<number[]> =>
  clip.getByTestId(testId).evaluateAll((list) => list.map((el) => Number(el.getAttribute("data-start"))));

/** Where the repeat marks of a clip are drawn, in beats from the clip start (all marks of a clip are one path). */
async function markStarts(page: Page, id: string): Promise<number[]> {
  const zoom = Number(await page.getByTestId("arrangement-view").getAttribute("data-pixels-per-beat"));
  const pixels = await clipEl(page, id).evaluate((clip) => {
    const svg = clip.querySelector("[data-testid=clip-loop-marks]");
    if (svg === null) return [];
    const left = svg.getBoundingClientRect().left - clip.getBoundingClientRect().left;
    const path = svg.querySelector("path")?.getAttribute("d") ?? "";
    // Each mark begins with the left end of its notch, 4 px before the boundary.
    return Array.from(path.matchAll(/M(-?[\d.]+) /g), (match) => left + Number(match[1]) + 4);
  });
  return pixels.map((x) => Math.round((x / zoom) * 1000) / 1000);
}

/** Checks that every repeat is painted where it belongs: `contentStart` = first drawn beat of a pass. */
async function expectPainted(page: Page, id: string, contentStart: number): Promise<void> {
  const zoom = Number(await page.getByTestId("arrangement-view").getAttribute("data-pixels-per-beat"));
  const offsets = await clipEl(page, id).evaluate((clip) => {
    const { left } = clip.getBoundingClientRect();
    return Array.from(clip.querySelectorAll("[data-testid=clip-repeat]")).map((repeat) => ({
      drawn: repeat.getBoundingClientRect().left - left,
      start: Number(repeat.getAttribute("data-start")),
    }));
  });
  for (const { drawn, start } of offsets)
    expect(Math.abs(drawn - (start + contentStart) * zoom)).toBeLessThanOrEqual(1.5);
}

async function midiClip(
  agent: EngineClient,
  name: string,
  notes: { pitch: number; start: number; length: number }[],
  length = 4,
): Promise<Clip> {
  const { track } = await agent.call("track.create", { kind: "midi", name });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start: 0, length, name });
  await agent.call("notes.add", { clipId: clip.id, notes });
  return clip;
}

async function audioClip(agent: EngineClient, name: string): Promise<Clip> {
  const { track } = await agent.call("track.create", { kind: "audio", name });
  const filePath = join(folder, "bar.wav");
  writeBar(filePath);
  const { clip } = await agent.call("clip.importAudio", { trackId: track.id, filePath, start: 0 });
  await agent.call("clip.update", { clipId: clip.id, name });
  return clip;
}

async function loop(
  agent: EngineClient,
  id: string,
  length: number,
  range: { loopStart?: number; loopLength?: number } = {},
): Promise<void> {
  await agent.call("clip.setLoop", { clipId: id, enabled: true, ...range });
  await agent.call("clip.resize", { clipId: id, length });
}

async function screenshot(page: Page, name: string): Promise<void> {
  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, `T-219-${name}`);
  await page.locator(".statusbar-engine-url").evaluate((element) => {
    element.textContent = "ws://127.0.0.1:PORT"; // the engine port is random; keep the image reproducible
  });
  await page.mouse.move(0, 719);
  await page.screenshot({ path });
  if (process.env["VIBE_UPDATE_SCREENSHOTS"] === "1") {
    mkdirSync(reportDir, { recursive: true });
    copyFileSync(path, resolve(reportDir, name));
  }
}

const riff = [
  { pitch: 48, start: 0, length: 0.9 },
  { pitch: 55, start: 1, length: 0.4 },
  { pitch: 58, start: 2, length: 0.4 },
  { pitch: 60, start: 3, length: 0.9 },
];

test.describe("T-219 at two device pixels per CSS pixel", () => {
  test.use({ deviceScaleFactor: 2 });

  test("T-219 AC1 AC2 looped MIDI and audio clips show every repeat, marks and a loop sign", async ({
    page,
    agent,
  }) => {
    await agent.call("transport.setTempo", { tempoBpm: 120 });
    const bass = await midiClip(agent, "Bass", riff);
    await loop(agent, bass.id, 20);
    // The loop is beats 1 to 4; the clip starts 1 beat into it and ends in the middle of a repeat.
    const lead = await midiClip(agent, "Lead", riff);
    await loop(agent, lead.id, 14, { loopStart: 1, loopLength: 3 });
    await agent.call("clip.setStart", { clipId: lead.id, start: 2 });
    const plain = await midiClip(agent, "Plain", riff, 20);
    const drums = await audioClip(agent, "Drums");
    await loop(agent, drums.id, 20);
    const cut = await audioClip(agent, "Cut");
    await loop(agent, cut.id, 14, { loopStart: 1, loopLength: 3 });
    await agent.call("clip.setStart", { clipId: cut.id, start: 2 });

    await openUi(page);
    const clip = (id: string): Locator => clipEl(page, id);

    // One bar over five bars.
    await expect.poll(() => starts(clip(bass.id), "clip-repeat")).toEqual([0, 4, 8, 12, 16]);
    expect(await markStarts(page, bass.id)).toEqual([4, 8, 12, 16]);
    await expect(clip(bass.id).getByTestId("clip-notes")).toHaveAttribute("data-note-count", "4");
    await expect(clip(bass.id).getByTestId("clip-loop-sign")).toBeVisible();
    await expect(clip(bass.id).getByTestId("clip-loop-sign")).toHaveText("5×");
    await expect(clip(bass.id)).toHaveAttribute("aria-label", "Bass (midi clip), looped");
    await expectPainted(page, bass.id, 0);
    // The marks are under the notes, so they never hide the start of one.
    for (const id of [bass.id, drums.id])
      expect(
        await clip(id).evaluate((element) => {
          const marks = element.querySelector(".clip-loop-marks");
          const body = element.querySelector(".clip-body");
          if (marks === null || body === null) throw new Error("no marks or body");
          const isLater = marks.compareDocumentPosition(body) & Node.DOCUMENT_POSITION_FOLLOWING;
          return isLater !== 0 && getComputedStyle(body).position === "relative";
        }),
      ).toBe(true);

    // With an offset and a part repeat at the end: repeats begin where the engine says.
    const engineLoop = async (id: string): Promise<number[]> => {
      const project = await agent.call("project.get", {});
      const found = project.tracks.flatMap((track) => track.clips).find((candidate) => candidate.id === id);
      if (found?.loop === undefined) throw new Error("not looped");
      const { offset, length } = found.loop;
      expect(offset).toBeGreaterThan(0);
      const all: number[] = [];
      for (let start = -offset; start < found.length; start += length) all.push(start);
      expect((all.at(-1) ?? 0) + length).toBeGreaterThan(found.length); // a part repeat
      return all;
    };
    for (const id of [lead.id, cut.id]) {
      const expected = await engineLoop(id);
      await expect.poll(() => starts(clip(id), "clip-repeat")).toEqual(expected);
      expect(await markStarts(page, id)).toEqual(expected.filter((start) => start > 0));
      await expect(clip(id).getByTestId("clip-loop-sign")).toBeVisible();
    }
    // The note on beat 0 is outside the loop.
    await expect(clip(lead.id).getByTestId("clip-notes")).toHaveAttribute("data-note-count", "3");
    await expectPainted(page, lead.id, 0);

    // Audio: the waveform of one pass in every repeat.
    const waveform = clip(drums.id).getByTestId("clip-waveform");
    await expect(waveform).toHaveAttribute("data-points", String(4 * 16));
    expect(Number(await waveform.getAttribute("data-peak"))).toBeGreaterThan(0.7);
    await expect.poll(() => starts(clip(drums.id), "clip-repeat")).toEqual([0, 4, 8, 12, 16]);
    expect(await markStarts(page, drums.id)).toEqual([4, 8, 12, 16]);
    await expectPainted(page, drums.id, 0);
    // This loop does not contain the loud first beat of the file.
    const cutPeak = clip(cut.id).getByTestId("clip-waveform");
    expect(Number(await cutPeak.getAttribute("data-peak"))).toBeLessThan(0.5);

    // AC3: not looped = no repeats, marks or sign.
    await expect(clip(plain.id).getByTestId("clip-notes")).toHaveAttribute("viewBox", /^0 0 20 /);
    for (const testId of ["clip-repeat", "clip-loop-marks", "clip-loop-sign"])
      await expect(clip(plain.id).getByTestId(testId)).toHaveCount(0);
    await expect(clip(plain.id)).toHaveAttribute("aria-label", "Plain (midi clip)");

    await screenshot(page, "looped-clips.png");
    await page.keyboard.press("+");
    await expect(waveform).toHaveAttribute("data-points", String(4 * 32));
    await expectPainted(page, drums.id, 0);
    await expectPainted(page, bass.id, 0);
    await screenshot(page, "looped-clips-zoomed.png");
  });
});

test("T-219 AC3 changing the notes or the loop updates all repeats; switching off shows the plain clip", async ({
  page,
  agent,
}) => {
  const midi = await midiClip(agent, "Bass", riff);
  const audio = await audioClip(agent, "Drums");
  await loop(agent, midi.id, 16);
  await loop(agent, audio.id, 16);
  await openUi(page);
  const midiEl = clipEl(page, midi.id);
  const audioEl = clipEl(page, audio.id);
  const notes = midiEl.getByTestId("clip-notes");
  const waveform = audioEl.getByTestId("clip-waveform");
  await expect(midiEl.getByTestId("clip-repeat")).toHaveCount(4);
  await expect(audioEl.getByTestId("clip-repeat")).toHaveCount(4);

  // All repeats show the one drawn pass, so a changed note changes them all.
  const pathBefore = await notes.locator("defs path").getAttribute("d");
  await agent.call("notes.add", { clipId: midi.id, notes: [{ pitch: 72, start: 0.5, length: 0.25 }] });
  await expect(notes).toHaveAttribute("data-note-count", "5");
  expect(await notes.locator("defs path").getAttribute("d")).not.toBe(pathBefore);
  const target = await notes.locator("defs > g").getAttribute("id");
  const hrefs = await midiEl
    .getByTestId("clip-repeat")
    .evaluateAll((list) => list.map((use) => use.getAttribute("href")));
  expect(hrefs).toEqual(Array(4).fill(`#${String(target)}`));

  // A shorter loop, then a longer clip.
  for (const [clip, element] of [
    [midi, midiEl],
    [audio, audioEl],
  ] as const) {
    await agent.call("clip.setLoop", { clipId: clip.id, enabled: true, loopStart: 0, loopLength: 2 });
    await expect(element.getByTestId("clip-repeat")).toHaveCount(8);
    await expect(element.getByTestId("clip-loop-marks")).toHaveCount(1);
    expect(await markStarts(page, clip.id)).toEqual([2, 4, 6, 8, 10, 12, 14]);
    await agent.call("clip.resize", { clipId: clip.id, length: 20 });
    await expect(element.getByTestId("clip-repeat")).toHaveCount(10);
  }
  await expect(notes).toHaveAttribute("data-note-count", "3");
  await expect(waveform).toHaveAttribute("data-points", String(2 * 16));

  // Gain shows in the waveform of every repeat.
  const peak = Number(await waveform.getAttribute("data-peak"));
  await agent.call("clip.setGain", { clipId: audio.id, gainDb: -6 });
  await expect
    .poll(async () => Number(await waveform.getAttribute("data-peak")))
    .toBeCloseTo(peak * 10 ** (-6 / 20), 2);

  for (const [clip, element] of [
    [midi, midiEl],
    [audio, audioEl],
  ] as const) {
    await agent.call("clip.setLoop", { clipId: clip.id, enabled: false });
    await expect(element.getByTestId("clip-loop-sign")).toHaveCount(0);
    await expect(element.getByTestId("clip-loop-marks")).toHaveCount(0);
    await expect(element.getByTestId("clip-repeat")).toHaveCount(0);
  }
  await expect(notes).toHaveAttribute("viewBox", /^0 0 2 /);
  await expect(waveform).toHaveAttribute("data-points", String(2 * 16));
});

test("T-219 AC4 a clip with 5000 repeats draws only the repeats in view while scrolling and zooming", async ({
  page,
  agent,
}) => {
  // One 1-beat loop each, MIDI and audio, 5000 times.
  const midi = await midiClip(agent, "Tick", [{ pitch: 60, start: 0, length: 0.5 }], 1);
  const audio = await audioClip(agent, "Hit");
  await loop(agent, midi.id, 5000);
  await loop(agent, audio.id, 5000, { loopStart: 0, loopLength: 1 });
  await openUi(page);
  const view = page.getByTestId("arrangement-view");
  await expect(clipEl(page, audio.id).getByTestId("clip-waveform")).toHaveCount(1);

  /** Repeats drawn, and whether they cover the visible part of the lane. */
  const drawn = (id: string) =>
    clipEl(page, id).evaluate((clip) => {
      const arrangement = clip.closest(".arrangement");
      const header = document.querySelector(".ruler-corner");
      if (arrangement === null || header === null) throw new Error("no arrangement");
      const viewLeft = arrangement.getBoundingClientRect().left;
      const viewRight = header.getBoundingClientRect().left;
      const zoom = Number(arrangement.getAttribute("data-pixels-per-beat"));
      const clipLeft = clip.getBoundingClientRect().left;
      const list = Array.from(clip.querySelectorAll("[data-testid=clip-repeat]"));
      const edges = list.map((el) => clipLeft + Number(el.getAttribute("data-start")) * zoom);
      return {
        repeats: list.length,
        elements: clip.querySelectorAll("*").length,
        limit: (viewRight - viewLeft + 4 * 512) / zoom + 2,
        covers:
          (edges[0] ?? Infinity) <= Math.max(viewLeft, clipLeft) + 1 &&
          (edges.at(-1) ?? -Infinity) + zoom >= Math.min(viewRight, clipLeft + 5000 * zoom) - 1,
      };
    });
  const check = async (): Promise<void> => {
    for (const id of [midi.id, audio.id]) {
      await expect.poll(async () => (await drawn(id)).covers).toBe(true);
      const result = await drawn(id);
      expect(result.repeats).toBeGreaterThan(0);
      expect(result.repeats).toBeLessThanOrEqual(result.limit);
      // Each repeat is one element; the marks are one for all, and the rest of a clip is a handful.
      expect(result.elements).toBeLessThanOrEqual(result.limit + 20);
    }
  };

  await check();
  const scrollTo = (left: number) => view.evaluate((element, x) => (element.scrollLeft = x), left);
  for (const beat of [100, 2500, 4980]) {
    await scrollTo(beat * 16);
    await check();
  }
  // In the middle, zoomed in to the maximum.
  await scrollTo(2500 * 16);
  await page.mouse.move(0, 0);
  for (const zoom of [32, 64, 128, 256]) {
    await page.keyboard.press("+");
    await expect(view).toHaveAttribute("data-pixels-per-beat", String(zoom));
    await check();
  }
  // Zoomed out until a repeat is too narrow to be drawn: one shape stands for all of them.
  for (const zoom of [128, 64, 32, 16, 8, 4, 2, 1]) {
    await page.keyboard.press("-");
    await expect(view).toHaveAttribute("data-pixels-per-beat", String(zoom));
    if (zoom >= 4) await check();
    // Marks need more room than notes: below 16 px per repeat they would merge into a band.
    for (const id of [midi.id, audio.id])
      await expect(clipEl(page, id).getByTestId("clip-loop-marks")).toHaveCount(zoom >= 16 ? 1 : 0);
  }
  for (const id of [midi.id, audio.id]) {
    const clip = clipEl(page, id);
    await expect(clip.getByTestId("clip-repeats-dense")).toHaveCount(1);
    await expect(clip.getByTestId("clip-repeat")).toHaveCount(0);
    await expect(clip.getByTestId("clip-loop-marks")).toHaveCount(0);
    await expect(clip.getByTestId("clip-loop-sign")).toHaveCount(1);
    expect((await drawn(id)).elements).toBeLessThanOrEqual(20);
  }
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: resolve(screenshotDir, "T-219-dense.png") });
});
