// T-030: piano roll view in the detail panel (double-click a MIDI clip; keyboard with note names, bars.beats
// ruler, velocity shading, zoom, scroll to the notes on opening). Note names use MIDI 60 = C4, as the schema.
import { copyFileSync, mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { NoteInput } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { engineUrl, expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");
// Committed copy linked from docs/reports/T-030.md; refreshed only with VIBE_UPDATE_SCREENSHOTS=1 (ADR-024).
const reportDir = resolve(uiDir, "..", "docs", "reports", "T-030");

/** Height of the piano roll ruler row (PianoRoll.tsx RULER_HEIGHT) and width of the keyboard. */
const RULER_HEIGHT = 20;
const KEYS_WIDTH = 56;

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

const arrangementClip = (page: Page, clipId: string): Locator =>
  page.locator(`[data-testid="clip"][data-clip-id="${clipId}"]`);
const pianoNote = (page: Page, noteId: string): Locator =>
  page.locator(`[data-testid="pianoroll-note"][data-note-id="${noteId}"]`);
const key = (page: Page, pitch: number): Locator => page.getByTestId(`pianoroll-key-${String(pitch)}`);

async function numberAttribute(locator: Locator, name: string): Promise<number> {
  return Number(await locator.getAttribute(name));
}

async function midiClip(
  agent: EngineClient,
  start: number,
  length: number,
  name = "Chords",
): Promise<{ trackId: string; clipId: string }> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start, length, name });
  return { trackId: track.id, clipId: clip.id };
}

/** Double-clicks the clip in the arrangement and waits until the piano roll has scrolled to its notes. */
async function openPianoRoll(page: Page, clipId: string): Promise<Locator> {
  await arrangementClip(page, clipId).dblclick();
  const roll = page.getByTestId("pianoroll");
  await expect(roll).toHaveAttribute("data-clip-id", clipId);
  const scroll = page.getByTestId("pianoroll-scroll");
  await expect(scroll).toHaveAttribute("data-opened", "true");
  return scroll;
}

/** Visible note area of the piano roll in page px (inside the scroll box, below the ruler, right of the keys). */
async function noteViewport(scroll: Locator): Promise<Box> {
  const { x, y, width, height } = await scroll.evaluate((element) => {
    const box = element.getBoundingClientRect();
    return {
      x: box.left + element.clientLeft,
      y: box.top + element.clientTop,
      width: element.clientWidth,
      height: element.clientHeight,
    };
  });
  return { x: x + KEYS_WIDTH, y: y + RULER_HEIGHT, width: width - KEYS_WIDTH, height: height - RULER_HEIGHT };
}

/** True if the element's centre is inside `view` and the element is the topmost one there (not covered). */
async function shownAt(page: Page, locator: Locator, view: Box): Promise<boolean> {
  const box = await boxOf(locator);
  const cx = box.x + box.width / 2;
  const cy = box.y + box.height / 2;
  if (cx < view.x || cx > view.x + view.width || cy < view.y || cy > view.y + view.height) return false;
  const handle = await locator.elementHandle();
  return page.evaluate(
    ({ element, x, y }) => {
      const hit = document.elementFromPoint(x, y);
      return hit !== null && element !== null && (hit === element || element.contains(hit));
    },
    { element: handle, x: cx, y: cy },
  );
}

/**
 * HSV saturation (0..1) of the element's computed background colour. Chromium reports color-mix() results as
 * `color(srgb r g b)` (0..1) and plain colours as `rgb(r, g, b)` (0..255); saturation does not depend on the scale.
 */
async function noteSaturation(locator: Locator): Promise<number> {
  const colour = await locator.evaluate((element) => getComputedStyle(element).backgroundColor);
  const channels = (colour.match(/[\d.]+/g) ?? []).map(Number).slice(0, 3);
  if (channels.length < 3) throw new Error(`unexpected colour ${colour}`);
  const max = Math.max(...channels);
  return max === 0 ? 0 : (max - Math.min(...channels)) / max;
}

test("T-030 AC1 notes added via RPC appear at the correct pitch row and x position (±1 px) within 500 ms", async ({
  page,
  agent,
}) => {
  // The clip starts at beat 4 (bar 2 in 4/4) so x must include the clip's song position.
  const { clipId } = await midiClip(agent, 4, 8);
  await openUi(page);
  await expect(arrangementClip(page, clipId)).toBeVisible();
  const scroll = await openPianoRoll(page, clipId);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(0);

  const notes: NoteInput[] = [
    { pitch: 60, start: 0, length: 1, velocity: 100 },
    { pitch: 64, start: 1.5, length: 0.5, velocity: 40 },
    { pitch: 67, start: 3, length: 2, velocity: 127 },
    // Clip beat 4 = song beat 8 = bar 3: checked against the ruler's own bar-3 mark below.
    { pitch: 69, start: 4, length: 1, velocity: 80 },
  ];
  const started = performance.now();
  const { noteIds } = await agent.call("notes.add", { clipId, notes });
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(notes.length, { timeout: 500 });
  const elapsedMs = performance.now() - started;
  console.log(`T-030 AC1: notes shown ${elapsedMs.toFixed(1)} ms after notes.add was sent`);
  test.info().annotations.push({ type: "AC1 latency", description: `${elapsedMs.toFixed(1)} ms` });
  expect(elapsedMs).toBeLessThan(500);

  const pixelsPerBeat = await numberAttribute(scroll, "data-pixels-per-beat");
  const rangeStart = await numberAttribute(scroll, "data-range-start");
  expect(rangeStart).toBe(4); // the bar line at the clip start
  const grid = await boxOf(page.getByTestId("pianoroll-grid"));
  const bar2 = await boxOf(page.getByTestId("pianoroll-ruler-bar-2"));
  await expect(page.getByTestId("pianoroll-ruler-bar-2")).toHaveText("2");
  expect(Math.abs(bar2.x - grid.x), "ruler bar 2 is the left edge of the note area").toBeLessThanOrEqual(1);

  for (const [index, note] of notes.entries()) {
    const id = noteIds[index];
    if (id === undefined) throw new Error("notes.add returned too few ids");
    const element = pianoNote(page, id);
    await expect(element).toHaveAttribute("data-pitch", String(note.pitch));
    const box = await boxOf(element);
    const row = await boxOf(key(page, note.pitch));
    const expectedX = grid.x + (4 + note.start - rangeStart) * pixelsPerBeat;
    expect(
      Math.abs(box.x - expectedX),
      `note ${id} x ${String(box.x)} vs ${String(expectedX)}`,
    ).toBeLessThanOrEqual(1);
    expect(Math.abs(box.width - note.length * pixelsPerBeat)).toBeLessThanOrEqual(1);
    expect(
      Math.abs(box.y - row.y),
      `note ${id} y ${String(box.y)} vs key row ${String(row.y)}`,
    ).toBeLessThanOrEqual(1);
    expect(Math.abs(box.height - row.height)).toBeLessThanOrEqual(1);
  }
  // The first note starts with the clip, i.e. on the bar 2 line of the ruler.
  expect(Math.abs((await boxOf(pianoNote(page, noteIds[0] ?? ""))).x - bar2.x)).toBeLessThanOrEqual(1);
  // Scale check independent of data-pixels-per-beat: on opening, the clip's two bars (bar 2 to bar 4) fill
  // the visible note area, so the ruler's bar-3 mark is in the middle of it, and the note at clip beat 4
  // starts exactly on that mark.
  const view = await noteViewport(scroll);
  const bar3 = await boxOf(page.getByTestId("pianoroll-ruler-bar-3"));
  await expect(page.getByTestId("pianoroll-ruler-bar-3")).toHaveText("3");
  expect(
    Math.abs(bar3.x - (view.x + view.width / 2)),
    `ruler bar 3 at ${String(bar3.x)} is in the middle of the fitted view (${String(view.x)} + ${String(view.width)} / 2)`,
  ).toBeLessThanOrEqual(1);
  const onBar3 = await boxOf(pianoNote(page, noteIds[3] ?? ""));
  expect(Math.abs(onBar3.x - bar3.x), "note at clip beat 4 starts on ruler bar 3").toBeLessThanOrEqual(1);
  expect(
    Math.abs(onBar3.width - (bar3.x - bar2.x) / 4),
    "one-beat note is a quarter of a bar",
  ).toBeLessThanOrEqual(1);
  // Keys carry note names with MIDI 60 = C4.
  await expect(key(page, 60)).toHaveAttribute("data-note-name", "C4");
  await expect(key(page, 60)).toHaveText("C4");
  await expect(key(page, 64)).toHaveAttribute("data-note-name", "E4");
  await expect(key(page, 61)).toHaveAttribute("data-note-name", "C#4");
  // Velocity shading: a louder note is drawn in a more saturated colour (velocity 40 < 80 < 100 < 127).
  const saturations: number[] = [];
  for (const index of [1, 3, 0, 2]) {
    saturations.push(await noteSaturation(pianoNote(page, noteIds[index] ?? "")));
  }
  for (let index = 1; index < saturations.length; index++) {
    expect(
      saturations[index] ?? 0,
      `saturations by rising velocity ${saturations.map((value) => value.toFixed(3)).join(" < ")}`,
    ).toBeGreaterThan((saturations[index - 1] ?? 0) + 0.02);
  }
  await expect(pianoNote(page, noteIds[1] ?? "")).toHaveAttribute("data-velocity", "40");

  // Changes refresh through project.changed: a moved note moves, a removed one disappears.
  await agent.call("notes.update", { clipId, notes: [{ id: noteIds[0] ?? "", pitch: 62, start: 2 }] });
  await expect(pianoNote(page, noteIds[0] ?? "")).toHaveAttribute("data-pitch", "62");
  const moved = await boxOf(pianoNote(page, noteIds[0] ?? ""));
  expect(Math.abs(moved.x - (grid.x + 2 * pixelsPerBeat))).toBeLessThanOrEqual(1);
  expect(Math.abs(moved.y - (await boxOf(key(page, 62))).y)).toBeLessThanOrEqual(1);
  await agent.call("notes.remove", { clipId, noteIds: [noteIds[1] ?? ""] });
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(notes.length - 1);
});

test("T-030 AC2 opening a clip whose notes are C5–E5 shows those rows without manual scrolling", async ({
  page,
  agent,
}) => {
  const { clipId } = await midiClip(agent, 0, 4);
  // C5 = 72, D5 = 74, E5 = 76 (MIDI 60 = C4).
  const { noteIds } = await agent.call("notes.add", {
    clipId,
    notes: [
      { pitch: 72, start: 0, length: 1, velocity: 100 },
      { pitch: 74, start: 1, length: 1, velocity: 90 },
      { pitch: 76, start: 2, length: 2, velocity: 80 },
    ],
  });
  await openUi(page);
  await expect(arrangementClip(page, clipId)).toBeVisible();
  const scroll = await openPianoRoll(page, clipId);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);

  // The view scrolled away from the top (pitch 127) to the notes by itself.
  const scrollTop = await scroll.evaluate((element) => element.scrollTop);
  expect(scrollTop).toBeGreaterThan(0);
  const view = await noteViewport(scroll);
  for (const pitch of [72, 74, 76]) {
    const row = await boxOf(key(page, pitch));
    expect(row.y, `row of pitch ${String(pitch)} below the ruler`).toBeGreaterThanOrEqual(view.y - 0.5);
    expect(row.y + row.height, `row of pitch ${String(pitch)} above the bottom`).toBeLessThanOrEqual(
      view.y + view.height + 0.5,
    );
  }
  await expect(key(page, 72)).toHaveAttribute("data-note-name", "C5");
  await expect(key(page, 72)).toHaveText("C5");
  await expect(key(page, 76)).toHaveAttribute("data-note-name", "E5");
  for (const id of noteIds) {
    expect(await shownAt(page, pianoNote(page, id), view), `note ${id} visible and not covered`).toBe(true);
  }
});

test("T-030 horizontal and vertical zoom change note size; Ctrl+wheel zooms around the mouse", async ({
  page,
  agent,
}) => {
  const { clipId } = await midiClip(agent, 0, 8);
  const { noteIds } = await agent.call("notes.add", {
    clipId,
    notes: [
      { pitch: 60, start: 0, length: 1, velocity: 100 },
      { pitch: 62, start: 2, length: 1, velocity: 100 },
    ],
  });
  await openUi(page);
  const scroll = await openPianoRoll(page, clipId);
  const note = pianoNote(page, noteIds[1] ?? "");
  const ppb = await numberAttribute(scroll, "data-pixels-per-beat");
  const rowHeight = await numberAttribute(scroll, "data-row-height");
  const width = (await boxOf(note)).width;

  await page.getByRole("button", { name: "Zoom in horizontally" }).click();
  await expect(scroll).toHaveAttribute("data-pixels-per-beat", String(ppb * 2));
  await expect.poll(async () => (await boxOf(note)).width).toBeCloseTo(width * 2, 0);
  await page.getByRole("button", { name: "Zoom out horizontally" }).click();
  await expect(scroll).toHaveAttribute("data-pixels-per-beat", String(ppb));

  await page.getByRole("button", { name: "Zoom in vertically" }).click();
  const taller = await numberAttribute(scroll, "data-row-height");
  expect(taller).toBeGreaterThan(rowHeight);
  await expect.poll(async () => (await boxOf(note)).height).toBeCloseTo(taller, 0);
  await page.getByRole("button", { name: "Zoom out vertically" }).click();
  await expect(scroll).toHaveAttribute("data-row-height", String(rowHeight));

  // Ctrl+wheel over the note keeps its left edge under the mouse.
  const before = await boxOf(note);
  await page.mouse.move(before.x, before.y + before.height / 2);
  await page.keyboard.down("Control");
  await page.mouse.wheel(0, -100);
  await page.keyboard.up("Control");
  await expect(scroll).toHaveAttribute("data-pixels-per-beat", String(ppb * 2));
  await expect.poll(async () => Math.abs((await boxOf(note)).x - before.x)).toBeLessThanOrEqual(1);
  // Alt+wheel zooms vertically and keeps the row under the mouse.
  await page.keyboard.down("Alt");
  await page.mouse.wheel(0, -100);
  await page.keyboard.up("Alt");
  await expect.poll(() => numberAttribute(scroll, "data-row-height")).toBeGreaterThan(rowHeight);
  const after = await boxOf(note);
  expect(before.y + before.height / 2).toBeGreaterThanOrEqual(after.y - 1);
  expect(before.y + before.height / 2).toBeLessThanOrEqual(after.y + after.height + 1);

  // Closing the clip brings back the detail panel hint.
  await page.getByRole("button", { name: "Close clip" }).click();
  await expect(page.getByTestId("pianoroll")).toHaveCount(0);
});

test("T-030 a failing notes.list shows an error with a retry button that loads the notes", async ({
  page,
  agent,
}) => {
  const { clipId } = await midiClip(agent, 0, 4);
  const { noteIds } = await agent.call("notes.add", {
    clipId,
    notes: [{ pitch: 60, start: 0, length: 1, velocity: 100 }],
  });
  // Answer notes.list with an engine error while `failing` is set (the arrangement's note preview also
  // calls it); everything else goes to the engine.
  let failing = true;
  await page.routeWebSocket(engineUrl(), (ws) => {
    const server = ws.connectToServer();
    ws.onMessage((message) => {
      const request = typeof message === "string" ? (JSON.parse(message) as Record<string, unknown>) : null;
      if (failing && request !== null && request["method"] === "notes.list") {
        ws.send(
          JSON.stringify({
            jsonrpc: "2.0",
            id: request["id"],
            error: {
              code: -32603,
              message: "simulated notes.list failure",
              data: { code: "internal_error" },
            },
          }),
        );
        return;
      }
      server.send(message);
    });
  });
  await openUi(page);
  await arrangementClip(page, clipId).dblclick();
  const error = page.getByTestId("pianoroll-error");
  await expect(error).toBeVisible();
  await expect(error).toContainText("Could not load the clip's notes");
  await expect(error).toContainText("simulated notes.list failure");
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(0);

  failing = false;
  await error.getByRole("button", { name: "Retry" }).click();
  await expect(error).toHaveCount(0);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
  await expect(pianoNote(page, noteIds[0] ?? "")).toBeVisible();
});

test("T-030 creating or opening a project closes the open clip", async ({ page, agent }, testInfo) => {
  const { clipId } = await midiClip(agent, 0, 4);
  await openUi(page);
  await openPianoRoll(page, clipId);
  const path = testInfo.outputPath("close-on-open.vibe");
  await agent.call("project.save", { path });

  await agent.call("project.new", {});
  await expect(page.getByTestId("pianoroll")).toHaveCount(0);

  // The opened project contains the same clip id again; the piano roll must not reappear by itself.
  await agent.call("project.open", { path });
  await expect(arrangementClip(page, clipId)).toBeVisible();
  await openPianoRoll(page, clipId);
  await agent.call("project.open", { path });
  await expect(page.getByTestId("pianoroll")).toHaveCount(0);
  await expect(arrangementClip(page, clipId)).toBeVisible();
});

test("T-030 AC3 screenshot of the piano roll", async ({ browser, agent }) => {
  const viewport = { width: 1280, height: 800 };
  const context = await browser.newContext({ viewport });
  const page = await context.newPage();
  await page.addInitScript(() => {
    // A taller detail panel than the default so the screenshot shows more rows.
    window.localStorage.setItem(
      "vibe-daw.layout.v1",
      JSON.stringify({
        browserWidth: 220,
        browserCollapsed: false,
        detailHeight: 380,
        detailCollapsed: false,
      }),
    );
  });

  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track: drums } = await agent.call("track.create", { kind: "midi", name: "Drums" });
  await agent.call("clip.createMidi", { trackId: drums.id, start: 0, length: 16, name: "Beat" });
  const { clipId } = await midiClip(agent, 4, 16, "Chords");
  await agent.call("clip.update", { clipId, color: "#FF9F43" });
  // Am - F - C - G, one bar each, with a melody on top; velocities vary to show the shading.
  const chords = [
    [57, 60, 64],
    [53, 57, 60],
    [55, 60, 64],
    [55, 59, 62],
  ];
  const notes: NoteInput[] = [];
  chords.forEach((chord, bar) => {
    chord.forEach((pitch, voice) => {
      notes.push({ pitch, start: bar * 4, length: 3.5, velocity: 60 + voice * 25 });
    });
  });
  const melody = [76, 74, 72, 74, 72, 71, 69, 67, 72, 74, 76, 79, 74, 72, 71, 72];
  melody.forEach((pitch, index) => {
    notes.push({ pitch, start: index, length: 0.75, velocity: 40 + ((index * 37) % 88) });
  });
  await agent.call("notes.add", { clipId, notes });

  await openUi(page);
  await openPianoRoll(page, clipId);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(notes.length);

  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, "T-030-pianoroll-1280x800.png");
  await page.locator(".statusbar-engine-url").evaluate((element) => {
    element.textContent = "ws://127.0.0.1:PORT"; // the engine port is random; keep the image reproducible
  });
  await page.mouse.move(0, viewport.height - 1); // no hover highlight in the image
  await page.screenshot({ path });
  if (process.env.VIBE_UPDATE_SCREENSHOTS === "1") {
    mkdirSync(reportDir, { recursive: true });
    copyFileSync(path, resolve(reportDir, "pianoroll-1280x800.png"));
  }
  await test.info().attach("T-030 piano roll 1280x800", { path, contentType: "image/png" });
  await context.close();
});
