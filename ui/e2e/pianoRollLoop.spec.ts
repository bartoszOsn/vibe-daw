// T-220: the piano roll of a looped clip shows and edits only the loop. Results are read from the engine
// (notes.list), and what is heard from rendered beats of the song.
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { Locator, Page } from "@playwright/test";
import type { NoteInput } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";
import {
  type Geometry,
  arrangementClip,
  drag,
  editor,
  expectSpans,
  geometry,
  listNotes,
  pianoNote,
  pointAt,
  saveScreenshot,
  selectedIds,
} from "./pianoRollHelpers";

interface LoopSetup {
  clipId: string;
  noteIds: readonly string[];
}

/** Opens a MIDI clip that is looped before the page sees it. The track has the drum synth (keys 36 to 50). */
async function openLooped(
  page: Page,
  agent: EngineClient,
  notes: NoteInput[],
  {
    start = 0,
    length = 20,
    loopStart = 0,
    loopLength = 4,
    trimStart = 0,
    loop = true,
  }: {
    start?: number;
    length?: number;
    loopStart?: number;
    loopLength?: number;
    /** Beats cut off at the left edge of the looped clip, which gives the loop an offset. */
    trimStart?: number;
    loop?: boolean;
  } = {},
): Promise<LoopSetup> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Drums" });
  await agent.call("device.addInstrument", { trackId: track.id, pluginId: "drumSynth" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start, length, name: "Beat" });
  const { noteIds } = await agent.call("notes.add", { clipId: clip.id, notes });
  if (loop) {
    await agent.call("clip.setLoop", { clipId: clip.id, enabled: true, loopStart, loopLength });
  }
  if (trimStart > 0) await agent.call("clip.setStart", { clipId: clip.id, start: start + trimStart });
  await openUi(page);
  await arrangementClip(page, clip.id).dblclick();
  await expect(page.getByTestId("pianoroll-scroll")).toHaveAttribute("data-opened", "true");
  return { clipId: clip.id, noteIds };
}

const brace = (page: Page): Locator => page.getByTestId("pianoroll-loop-brace");
const sign = (page: Page): Locator => page.getByTestId("pianoroll-loop-sign");
const outsideButton = (page: Page): Locator => page.getByTestId("pianoroll-outside-notes");
const playhead = (page: Page): Locator => page.getByTestId("pianoroll-playhead");
const shownStarts = (page: Page): Promise<number[]> =>
  page
    .getByTestId("pianoroll-note")
    .evaluateAll((notes) => notes.map((note) => Number(note.getAttribute("data-start"))));

/** The song beats that the brace covers. */
async function braceBeats(page: Page, g: Geometry): Promise<[number, number]> {
  const box = await brace(page).boundingBox();
  if (box === null) throw new Error("no loop brace");
  const beatAt = (x: number): number => g.rangeStart + (x - g.grid.x) / g.pixelsPerBeat;
  return [beatAt(box.x), beatAt(box.x + box.width)];
}

/** The note area can be scrolled sideways by at most a pixel. */
async function expectNoSidewaysScroll(page: Page): Promise<void> {
  const hidden = await page
    .getByTestId("pianoroll-scroll")
    .evaluate((element) => element.scrollWidth - element.clientWidth);
  expect(hidden).toBeLessThanOrEqual(1);
}

/** For each half beat of the song from `from` to `to`: true if it is not silent in a render. */
async function heardHalfBeats(agent: EngineClient, from: number, to: number): Promise<boolean[]> {
  const folder = mkdtempSync(join(tmpdir(), "vibe-t220-"));
  try {
    const path = join(folder, "song.wav");
    const { lengthSamples } = await agent.call("project.render", { path, start: from, end: to });
    // 32-bit float stereo.
    const file = readFileSync(path);
    const data = file.indexOf("data", 12, "latin1") + 8;
    expect(file.length - data).toBeGreaterThanOrEqual(lengthSamples * 8);
    const framesPerHalfBeat = lengthSamples / (2 * (to - from));
    return Array.from({ length: 2 * (to - from) }, (_, index) => {
      let peak = 0;
      for (
        let frame = Math.ceil(index * framesPerHalfBeat);
        frame < (index + 1) * framesPerHalfBeat;
        frame++
      ) {
        peak = Math.max(peak, Math.abs(file.readFloatLE(data + frame * 8)));
      }
      return peak > 0.01;
    });
  } finally {
    rmSync(folder, { recursive: true, force: true });
  }
}

/** Half beats 0 to `count` in which one of the content beats `starts` begins in a loop of `loopLength` beats. */
const repeated = (starts: number[], loopLength: number, count: number, offset = 0): boolean[] =>
  Array.from({ length: count }, (_, index) => starts.includes((index / 2 + offset) % loopLength));

const HAT = 42;
const SNARE = 38;

test("T-220 AC1 a one-bar loop over 5 bars opens as one bar with its notes and a loop sign", async ({
  page,
  agent,
}) => {
  await openLooped(
    page,
    agent,
    [0, 1, 2, 3].map((start) => ({ pitch: 36 + 2 * start, start, length: 0.5 })),
  );
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(4);
  const g = await geometry(page);
  expect(g.rangeStart).toBe(0);
  // One bar fills the width; there is nothing to scroll to.
  const view = await page.getByTestId("pianoroll-scroll").boundingBox();
  expect(4 * g.pixelsPerBeat).toBeGreaterThan((view?.width ?? 0) * 0.9);
  await expectNoSidewaysScroll(page);
  await expect(page.getByTestId("pianoroll-ruler-bar-1")).toBeVisible();
  const [from, to] = await braceBeats(page, g);
  expect(from).toBeCloseTo(0, 1);
  expect(to).toBeCloseTo(4, 1);
  await expect(brace(page)).toHaveText("5×");
  await expect(sign(page)).toHaveText("5×");
  await expect(sign(page)).toHaveAccessibleName(/^Loop of 4 beats, plays 5×/);
  await expect(outsideButton(page)).toHaveCount(0);
  await saveScreenshot(page, "T-220", "looped");
});

test("T-220 AC1 a loop with an offset, and one longer than the clip, are shown whole and in the right place", async ({
  page,
  agent,
}) => {
  // Content 4 to 8 is looped; the clip was cut by one beat on the left and ends in the middle of a repeat.
  const { clipId } = await openLooped(
    page,
    agent,
    [
      { pitch: 36, start: 4, length: 0.5 },
      { pitch: 38, start: 5.5, length: 0.5 },
      { pitch: 42, start: 7, length: 1 },
    ],
    { start: 8, length: 18, loopStart: 4, trimStart: 1 },
  );
  await expect(arrangementClip(page, clipId)).toHaveAttribute("data-start", "9");
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
  let g = await geometry(page);
  expect(g.rangeStart).toBe(8);
  await expectNoSidewaysScroll(page);
  // Each note is where it is heard in the first repeat (8 to 12).
  for (const [start, songBeat] of [
    [4, 8],
    [5.5, 9.5],
    [7, 11],
  ] as const) {
    const box = await page.locator(`[data-testid="pianoroll-note"][data-start="${start}"]`).boundingBox();
    expect(Math.abs((box?.x ?? 0) - pointAt(g, songBeat, 60).x)).toBeLessThanOrEqual(1);
  }
  await expect(sign(page)).toHaveText("4.25×");
  await agent.call("transport.setPosition", { position: 13.5 });
  await expect(playhead(page)).toHaveAttribute("data-beat", "5.5");
  await saveScreenshot(page, "T-220", "looped-with-offset");

  // Longer than the clip: all 12 beats can be reached.
  await agent.call("clip.setLoop", { clipId, enabled: true, loopStart: 0, loopLength: 12 });
  await agent.call("clip.resize", { clipId, length: 6 });
  await expect(sign(page)).toHaveText("0.5×");
  g = await geometry(page);
  const [from, to] = await braceBeats(page, g);
  expect(to - from).toBeCloseTo(12, 1);
  expect(g.grid.width).toBeGreaterThanOrEqual(12 * g.pixelsPerBeat - 1);
});

test("T-220 AC2 notes are drawn, moved and pasted inside the loop and heard in every repeat", async ({
  page,
  agent,
}) => {
  const { clipId } = await openLooped(page, agent, [{ pitch: HAT, start: 0, length: 0.25 }]);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
  expect(await heardHalfBeats(agent, 0, 20)).toEqual(repeated([0], 4, 40));
  const g = await geometry(page);

  // Drawn at the last beat and dragged past the loop end: it ends there.
  await editor(page).focus();
  await page.keyboard.press("b");
  await drag(page, pointAt(g, 3.05, SNARE), {
    x: pointAt(g, 3.95, SNARE).x + 200,
    y: pointAt(g, 0, SNARE).y,
  });
  await expectSpans(agent, clipId, [
    [HAT, 0, 0.25],
    [SNARE, 3, 1],
  ]);
  await page.keyboard.press("b");
  expect(await heardHalfBeats(agent, 0, 20)).toEqual(repeated([0, 3], 4, 40));

  // Moved: with the mouse to beat 1, with the arrow keys no further than the loop.
  await drag(page, pointAt(g, 0.12, HAT), pointAt(g, 1.12, HAT));
  await expectSpans(agent, clipId, [
    [HAT, 1, 0.25],
    [SNARE, 3, 1],
  ]);
  for (let press = 0; press < 20; press++) await page.keyboard.press("ArrowRight");
  await expectSpans(agent, clipId, [
    [SNARE, 3, 1],
    [HAT, 4 - g.snapStep, 0.25],
  ]);
  for (let press = 0; press < 40; press++) await page.keyboard.press("ArrowLeft");
  await expectSpans(agent, clipId, [
    [HAT, 0, 0.25],
    [SNARE, 3, 1],
  ]);

  // Pasted at the clicked place.
  await page.keyboard.press("Control+c");
  const place = pointAt(g, 2.02, 40);
  await page.mouse.click(place.x, place.y);
  await expect(page.getByTestId("pianoroll-paste-marker")).toHaveAttribute("data-beat", "2");
  await page.keyboard.press("Control+v");
  await expectSpans(agent, clipId, [
    [HAT, 0, 0.25],
    [HAT, 2, 0.25],
    [SNARE, 3, 1],
  ]);
  expect(await heardHalfBeats(agent, 0, 20)).toEqual(repeated([0, 2, 3], 4, 40));
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-220 AC2 the same in a loop with an offset that does not begin at the first content beat", async ({
  page,
  agent,
}) => {
  const { clipId } = await openLooped(page, agent, [{ pitch: HAT, start: 5, length: 0.25 }], {
    start: 8,
    length: 11,
    loopStart: 4,
    trimStart: 1,
  });
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
  const g = await geometry(page);
  // The loop is shown at beats 8 to 12 of the song.
  await page.mouse.dblclick(pointAt(g, 11.02, SNARE).x, pointAt(g, 11.02, SNARE).y);
  await expect.poll(async () => (await listNotes(agent, clipId)).map(({ start }) => start)).toEqual([5, 7]);
  // To the left as far as the loop start.
  await drag(page, pointAt(g, 9.12, HAT), pointAt(g, 8.02, HAT));
  await expect.poll(async () => (await listNotes(agent, clipId)).map(({ start }) => start)).toEqual([4, 7]);
  await page.keyboard.press("ArrowLeft");
  // The paste goes to the playhead, which is in the second repeat.
  await agent.call("transport.setPosition", { position: 14 });
  await expect(playhead(page)).toHaveAttribute("data-beat", "6");
  await page.keyboard.press("Control+c");
  await page.keyboard.press("Control+v");
  await expect
    .poll(async () => (await listNotes(agent, clipId)).map(({ start }) => start))
    .toEqual([4, 6, 7]);
  // The clip plays beats 9 to 19, the first repeat from content beat 5 on.
  expect(await heardHalfBeats(agent, 9, 19)).toEqual(repeated([0, 2, 3], 4, 20, 1));
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-220 AC2 nothing can be drawn or pasted beside the loop, and a resize stops at its end", async ({
  page,
  agent,
}) => {
  // A loop of two beats: the rest of the bar is shaded.
  const { clipId } = await openLooped(page, agent, [{ pitch: HAT, start: 1, length: 0.25 }], {
    loopLength: 2,
  });
  await expect(sign(page)).toHaveText("10×");
  const g = await geometry(page);
  const beside = pointAt(g, 3, SNARE);
  await page.mouse.dblclick(beside.x, beside.y);
  await page.mouse.click(beside.x, beside.y);
  await expect(page.getByTestId("pianoroll-paste-marker")).toHaveCount(0);
  await drag(page, pointAt(g, 1.24, HAT), pointAt(g, 3.5, HAT));
  await expectSpans(agent, clipId, [[HAT, 1, 1]]);
  await page.keyboard.press("Control+d");
  await expect(page.getByTestId("pianoroll-notice")).toHaveText("Nothing added: no room before the loop end");
  await expectSpans(agent, clipId, [[HAT, 1, 1]]);
});

test("T-220 notes outside the loop are kept: the toolbar counts them and shows them on request", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openLooped(
    page,
    agent,
    [
      { pitch: 36, start: 1, length: 0.5 },
      { pitch: 38, start: 5, length: 0.5 },
      { pitch: 42, start: 13, length: 0.5 },
    ],
    { loopStart: 4 },
  );
  await expect(outsideButton(page)).toHaveText("2 notes outside the loop");
  expect(await shownStarts(page)).toEqual([5]);
  // What is not shown is not selected, so Delete cannot remove it unseen.
  await editor(page).focus();
  await page.keyboard.press("Control+a");
  expect(await selectedIds(page)).toEqual([noteIds[1]]);
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await listNotes(agent, clipId)).length).toBe(2);
  await agent.call("edit.undo", {});
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);

  await outsideButton(page).click();
  await expect(outsideButton(page)).toHaveAttribute("aria-pressed", "true");
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
  await expect(page.locator('[data-testid="pianoroll-note"][data-outside]')).toHaveCount(2);
  await expect(pianoNote(page, noteIds[0] ?? "")).toBeInViewport();
  await expect(pianoNote(page, noteIds[2] ?? "")).toBeInViewport();
  await saveScreenshot(page, "T-220", "notes-outside-shown");
  // A note before the loop comes into it with one step to the right.
  const box = await pianoNote(page, noteIds[0] ?? "").boundingBox();
  if (box === null) throw new Error("note not drawn");
  await page.mouse.click(box.x + box.width / 2, box.y + box.height / 2);
  await page.keyboard.press("ArrowRight");
  await expect
    .poll(async () => (await listNotes(agent, clipId)).map(({ start }) => start))
    .toEqual([4, 5, 13]);
  await expect(outsideButton(page)).toHaveText("1 note outside the loop");
  await outsideButton(page).click();
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
  await expectNoSidewaysScroll(page);
});

test("T-220 the open piano roll follows a loop that an agent switches on, changes and undoes", async ({
  page,
  agent,
}) => {
  const { clipId } = await openLooped(
    page,
    agent,
    [
      { pitch: 36, start: 0, length: 0.5 },
      { pitch: 38, start: 5, length: 0.5 },
    ],
    { length: 16, loop: false },
  );
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
  await expect(brace(page)).toHaveCount(0);
  await expect(sign(page)).toHaveCount(0);

  await agent.call("clip.setLoop", { clipId, enabled: true, loopStart: 0, loopLength: 4 });
  await expect(sign(page)).toHaveText("4×");
  const g = await geometry(page);
  expect((await braceBeats(page, g))[1]).toBeCloseTo(4, 1);
  await expect(outsideButton(page)).toHaveText("1 note outside the loop");
  const place = pointAt(g, 3.02, 40);
  await page.mouse.click(place.x, place.y);
  await expect(page.getByTestId("pianoroll-paste-marker")).toHaveCount(1);

  // The clicked place is not in the new loop.
  await agent.call("clip.setLoop", { clipId, enabled: true, loopStart: 4, loopLength: 2 });
  await expect(sign(page)).toHaveText("8×");
  await expect(page.getByTestId("pianoroll-paste-marker")).toHaveCount(0);
  await expect(page.locator('[data-testid="pianoroll-note"][data-outside]')).toHaveCount(0);
  await agent.call("edit.undo", {});
  await expect(sign(page)).toHaveText("4×");
  await agent.call("edit.undo", {});
  await expect(sign(page)).toHaveCount(0);
  await expect(brace(page)).toHaveCount(0);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
  await expect(page.locator('[data-testid="pianoroll-note"][data-outside]')).toHaveCount(0);
});

test("T-220 AC3 the playhead runs through the loop on every repeat and is hidden outside the clip", async ({
  page,
  agent,
}) => {
  // The clip plays beats 1 to 11: repeats from -3 (cut), 1 + 3 = 4 and 8 (part of one).
  await openLooped(page, agent, [{ pitch: HAT, start: 0, length: 0.25 }], { length: 11, trimStart: 1 });
  const g = await geometry(page);
  for (const [position, beat] of [
    [1, 1],
    [3.5, 3.5],
    [4, 0],
    [6, 2],
    [8, 0],
    [10.5, 2.5],
  ] as const) {
    await agent.call("transport.setPosition", { position });
    await expect(playhead(page)).toHaveAttribute("data-position", String(position));
    await expect(playhead(page)).toHaveAttribute("data-beat", String(beat));
    const x = (await playhead(page).boundingBox())?.x ?? 0;
    expect(Math.abs(x - pointAt(g, beat, 60).x)).toBeLessThanOrEqual(1);
  }
  for (const position of [0.5, 11, 14]) {
    await agent.call("transport.setPosition", { position });
    await expect(page.getByTestId("playhead").first()).toHaveAttribute("data-position", String(position));
    await expect(playhead(page)).toHaveCount(0);
  }

  // While playing: it jumps back at every repeat, and disappears at the clip end.
  await agent.call("transport.setTempo", { tempoBpm: 240 });
  await agent.call("transport.setPosition", { position: 0 });
  await page.evaluate(() => {
    const seen: (number | null)[] = [];
    (window as unknown as { seen: typeof seen }).seen = seen;
    const look = (): void => {
      const beat = document.querySelector('[data-testid="pianoroll-playhead"]')?.getAttribute("data-beat");
      seen.push(beat === undefined || beat === null ? null : Number(beat));
      requestAnimationFrame(look);
    };
    look();
  });
  await agent.call("transport.play", {});
  await expect
    .poll(async () => (await agent.call("transport.get", {})).position, { timeout: 15_000 })
    .toBeGreaterThan(12);
  await agent.call("transport.pause", {});
  const seen = await page.evaluate(() => (window as unknown as { seen: (number | null)[] }).seen);
  const beats = seen.filter((beat) => beat !== null);
  expect(Math.min(...beats)).toBeGreaterThanOrEqual(0);
  expect(Math.max(...beats)).toBeLessThan(4);
  const jumps = beats.filter((beat, index) => index > 0 && beat < (beats[index - 1] ?? 0));
  expect(jumps).toHaveLength(2);
  await expect(playhead(page)).toHaveCount(0);
});

test("T-220 AC3 a clip without a loop looks as before", async ({ page, agent }) => {
  await openLooped(
    page,
    agent,
    [
      { pitch: 36, start: 0, length: 0.5 },
      { pitch: 38, start: 5, length: 0.5 },
      { pitch: 42, start: 19, length: 3 },
    ],
    { loop: false },
  );
  // The clip of 20 beats and the bar in which the last note ends.
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
  const g = await geometry(page);
  expect(g.grid.width).toBeGreaterThanOrEqual(24 * g.pixelsPerBeat - 1);
  await agent.call("transport.setPosition", { position: 2 });
  await expect(page.getByTestId("playhead").first()).toHaveAttribute("data-position", "2");
  for (const part of [brace(page), sign(page), outsideButton(page), playhead(page)]) {
    await expect(part).toHaveCount(0);
  }
  await expect(page.locator("[data-outside]")).toHaveCount(0);
  await saveScreenshot(page, "T-220", "unlooped");
});
