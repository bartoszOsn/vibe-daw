// T-028 clip editing in the arrangement: one test per gesture (AC1) checked against project.get, the
// 1/16 snap (AC2), and for every gesture that changes the project one edit.undo restoring the previous
// project.get exactly (AC3), also for gestures on several selected clips (sent as one edit.batch).
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { Locator, Page } from "@playwright/test";
import type { Clip, Project } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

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

const clipEl = (page: Page, clipId: string): Locator => page.locator(`.clip[data-clip-id="${clipId}"]`);
const lane = (page: Page, trackId: string): Locator => page.getByTestId(`lane-${trackId}`);

async function pixelsPerBeat(page: Page): Promise<number> {
  return Number(await page.getByTestId("arrangement-view").getAttribute("data-pixels-per-beat"));
}

async function snapStep(page: Page): Promise<number> {
  return Number(await page.getByTestId("arrangement-view").getAttribute("data-snap-step"));
}

const project = (agent: EngineClient): Promise<Project> => agent.call("project.get", {});

async function clipsOf(agent: EngineClient, trackId: string): Promise<readonly Clip[]> {
  const track = (await project(agent)).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track.clips;
}

const placement = (clips: readonly Clip[]) => clips.map(({ start, length }) => ({ start, length }));

/** AC3: one edit.undo restores exactly the project before the gesture. */
async function expectOneUndoRestores(agent: EngineClient, before: Project): Promise<void> {
  await agent.call("edit.undo", {});
  expect(await project(agent)).toEqual(before);
}

/** AC3 for a left-edge drag: it was one clip.setStart (a single command, so a single undo step). */
async function expectOneSetStartUndoRestores(agent: EngineClient, before: Project): Promise<void> {
  const undone = await agent.call("edit.undo", {});
  expect(undone.description).toBe("clip.setStart");
  expect(await project(agent)).toEqual(before);
}

async function midiTrackWithClip(
  agent: EngineClient,
  start: number,
  length: number,
  name = "Keys",
): Promise<{ trackId: string; clipId: string }> {
  const { track } = await agent.call("track.create", { kind: "midi", name });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start, length, name: "Riff" });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [
      { pitch: 60, start: 0, length: 1, velocity: 100 },
      { pitch: 64, start: 2.5, length: 1, velocity: 90 },
    ],
  });
  return { trackId: track.id, clipId: clip.id };
}

/** Viewport point at `beat` (song position) and the vertical middle of the track's lane. */
async function pointAt(page: Page, trackId: string, beat: number): Promise<{ x: number; y: number }> {
  const box = await boxOf(lane(page, trackId));
  return { x: box.x + beat * (await pixelsPerBeat(page)), y: box.y + box.height / 2 };
}

/** Presses at `from`, moves in steps to `to` and releases (a real drag with pointer moves). */
async function drag(page: Page, from: { x: number; y: number }, to: { x: number; y: number }): Promise<void> {
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 8 });
  await page.mouse.up();
}

test.afterEach(async ({ page }) => {
  // No gesture may end with a failed command.
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-028 AC1 select: click selects a clip, Shift/Ctrl+click toggle more, an empty lane click clears (view state only)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId: a } = await midiTrackWithClip(agent, 0, 4);
  const { clip: b } = await agent.call("clip.createMidi", { trackId, start: 8, length: 4 });
  const { clip: c } = await agent.call("clip.createMidi", { trackId, start: 16, length: 4 });
  await openUi(page);
  const before = await project(agent);

  await clipEl(page, a).click({ position: { x: 10, y: 20 } });
  await expect(clipEl(page, a)).toHaveAttribute("data-selected", "true");
  await expect(clipEl(page, b.id)).toHaveAttribute("data-selected", "false");
  // Clicking a clip selects its track too.
  await expect(page.getByRole("listitem", { name: "Keys" })).toHaveAttribute("aria-current", "true");

  await clipEl(page, b.id).click({ position: { x: 10, y: 20 }, modifiers: ["Shift"] });
  await clipEl(page, c.id).click({ position: { x: 10, y: 20 }, modifiers: ["Control"] });
  for (const id of [a, b.id, c.id]) await expect(clipEl(page, id)).toHaveAttribute("data-selected", "true");
  await expect(page.getByRole("img", { name: "Riff (midi clip), selected" })).toHaveCount(1);

  // Ctrl+click on a selected clip removes it from the selection.
  await clipEl(page, b.id).click({ position: { x: 10, y: 20 }, modifiers: ["Control"] });
  await expect(clipEl(page, b.id)).toHaveAttribute("data-selected", "false");
  await expect(clipEl(page, a)).toHaveAttribute("data-selected", "true");

  // A plain click on a selected clip selects only that clip.
  await clipEl(page, c.id).click({ position: { x: 10, y: 20 } });
  await expect(clipEl(page, a)).toHaveAttribute("data-selected", "false");
  await expect(clipEl(page, c.id)).toHaveAttribute("data-selected", "true");

  // A click on an empty part of a lane clears the selection.
  const empty = await pointAt(page, trackId, 26);
  await page.mouse.click(empty.x, empty.y);
  await expect(page.locator('.clip[data-selected="true"]')).toHaveCount(0);

  // Selection is view state: the engine's project did not change.
  expect(await project(agent)).toEqual(before);
});

test("T-028 AC1 AC3 double-click on an empty MIDI lane creates a one-bar clip there (one undo step)", async ({
  page,
  agent,
}) => {
  const { track: midi } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { track: audio } = await agent.call("track.create", { kind: "audio", name: "Drums" });
  await agent.call("transport.setTimeSignature", { numerator: 3, denominator: 4 });
  await openUi(page);
  await expect(page.getByTestId("ruler")).toHaveAttribute("data-time-signature", "3/4");
  const before = await project(agent);
  const step = await snapStep(page);

  // An empty audio lane does not create anything.
  const onAudio = await pointAt(page, audio.id, 5.3);
  await page.mouse.dblclick(onAudio.x, onAudio.y);

  const at = await pointAt(page, midi.id, 9.3);
  await page.mouse.dblclick(at.x, at.y);
  const expectedStart = Math.floor(9.3 / step) * step;
  // One bar of 3/4 = 3 beats, starting on the edit grid left of the click.
  await expect
    .poll(async () => placement(await clipsOf(agent, midi.id)))
    .toEqual([{ start: expectedStart, length: 3 }]);
  expect(await clipsOf(agent, audio.id)).toEqual([]);
  const [created] = await clipsOf(agent, midi.id);
  if (created === undefined) throw new Error("no clip created");
  await expect(clipEl(page, created.id)).toHaveAttribute("data-selected", "true");

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 dragging a clip moves it, snapped to the grid (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  const before = await project(agent);
  const step = await snapStep(page);
  expect(step).toBe(0.5); // 4/4 at the initial 16 px/beat

  // Grab the clip at beat 5 and drop it 3.1 beats to the right: start 4 + 3.1 snaps to 7.
  await drag(page, await pointAt(page, trackId, 5), await pointAt(page, trackId, 8.1));
  await expect.poll(async () => placement(await clipsOf(agent, trackId))).toEqual([{ start: 7, length: 4 }]);
  await expect(clipEl(page, clipId)).toHaveAttribute("data-start", "7");
  const moved = await project(agent);
  // Same clip (id), same notes.
  expect(moved.tracks[0]?.clips[0]?.id).toBe(clipId);
  expect(moved.tracks[0]?.clips[0]?.notesHash).toBe(before.tracks[0]?.clips[0]?.notesHash);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 Alt-dragging a clip moves it without snapping (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  const before = await project(agent);
  const zoom = await pixelsPerBeat(page);

  const from = await pointAt(page, trackId, 5);
  const dx = Math.round(3.3 * zoom); // whole px, so the expected beat delta is exact
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.keyboard.down("Alt");
  await page.mouse.move(from.x + dx, from.y, { steps: 8 });
  await page.mouse.up();
  await page.keyboard.up("Alt");

  const expected = 4 + dx / zoom;
  await expect.poll(async () => (await clipsOf(agent, trackId))[0]?.start).toBeCloseTo(expected, 6);
  const start = (await clipsOf(agent, trackId))[0]?.start ?? 0;
  expect(start % (await snapStep(page))).not.toBe(0);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC2 moving a clip with snap at 1/16 lands on a 0.25-beat multiple", async ({ page, agent }) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  // Zoom in once (32 px/beat): the edit grid becomes 1/16 notes.
  await page.keyboard.press("+");
  await expect.poll(() => pixelsPerBeat(page)).toBe(32);
  await expect.poll(() => snapStep(page)).toBe(0.25);
  const before = await project(agent);

  // Drop 2.37 beats right: unsnapped 6.37, snapped to the nearest 1/16 = 6.25.
  await drag(page, await pointAt(page, trackId, 4.5), await pointAt(page, trackId, 6.87));
  await expect.poll(async () => (await clipsOf(agent, trackId))[0]?.start).toBe(6.25);
  const start = (await clipsOf(agent, trackId))[0]?.start ?? Number.NaN;
  expect(Number.isInteger(start / 0.25)).toBe(true);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 dragging a clip's right edge resizes it (one undo step)", async ({ page, agent }) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  const handle = clipEl(page, clipId).getByTestId("clip-resize-end");
  const box = await boxOf(handle);
  const before = await project(agent);

  // The edge is at beat 8; drag it 2.1 beats right (8 + 2.1 snaps to 10 on the 1/8 grid).
  const from = { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  await drag(page, from, { x: from.x + 2.1 * (await pixelsPerBeat(page)), y: from.y });
  await expect.poll(async () => placement(await clipsOf(agent, trackId))).toEqual([{ start: 4, length: 6 }]);
  await expect(clipEl(page, clipId)).toHaveAttribute("data-length", "6");

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 Delete removes the selected clip (one undo step)", async ({ page, agent }) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  const { clip: other } = await agent.call("clip.createMidi", { trackId, start: 12, length: 2 });
  await openUi(page);
  const before = await project(agent);

  await clipEl(page, clipId).click({ position: { x: 10, y: 20 } });
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await clipsOf(agent, trackId)).map((clip) => clip.id)).toEqual([other.id]);
  await expect(clipEl(page, clipId)).toHaveCount(0);
  // The track was not deleted (Delete on a clip selection is not the track header's Delete).
  expect((await project(agent)).tracks).toHaveLength(1);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 Shift+click multi-selection: Delete removes all selected clips (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId: a } = await midiTrackWithClip(agent, 0, 4);
  const { clip: b } = await agent.call("clip.createMidi", { trackId, start: 8, length: 4 });
  const { clip: c } = await agent.call("clip.createMidi", { trackId, start: 16, length: 4 });
  await openUi(page);
  const before = await project(agent);

  await clipEl(page, a).click({ position: { x: 10, y: 20 } });
  await clipEl(page, c.id).click({ position: { x: 10, y: 20 }, modifiers: ["Shift"] });
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await clipsOf(agent, trackId)).map((clip) => clip.id)).toEqual([b.id]);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 Ctrl+D duplicates several selected clips as one block (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId: a } = await midiTrackWithClip(agent, 0, 4);
  const { clip: b } = await agent.call("clip.createMidi", { trackId, start: 8, length: 4 });
  await openUi(page);
  const before = await project(agent);

  await clipEl(page, a).click({ position: { x: 10, y: 20 } });
  await clipEl(page, b.id).click({ position: { x: 10, y: 20 }, modifiers: ["Shift"] });
  await page.keyboard.press("Control+d");
  // The block 0..12 is copied right after itself, keeping the distance between the clips.
  await expect
    .poll(async () => placement(await clipsOf(agent, trackId)))
    .toEqual([
      { start: 0, length: 4 },
      { start: 8, length: 4 },
      { start: 12, length: 4 },
      { start: 20, length: 4 },
    ]);
  const copies = (await clipsOf(agent, trackId)).slice(2).map((clip) => clip.id);
  for (const id of copies) await expect(clipEl(page, id)).toHaveAttribute("data-selected", "true");
  for (const id of [a, b.id]) await expect(clipEl(page, id)).toHaveAttribute("data-selected", "false");

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 Ctrl+E splits several selected clips at the clicked position (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId: keys, clipId: a } = await midiTrackWithClip(agent, 0, 8, "Keys");
  const { trackId: bass, clipId: b } = await midiTrackWithClip(agent, 0, 8, "Bass");
  await openUi(page);
  await expect(clipEl(page, b)).toBeVisible();
  const before = await project(agent);
  const zoom = await pixelsPerBeat(page);

  await clipEl(page, a).click({ position: { x: 2.2 * zoom, y: 20 } });
  // The last click (beat 3.1, snapped to 3) is the split position for every selected clip.
  await clipEl(page, b).click({ position: { x: 3.1 * zoom, y: 20 }, modifiers: ["Shift"] });
  await page.keyboard.press("Control+e");
  for (const trackId of [keys, bass]) {
    await expect
      .poll(async () => placement(await clipsOf(agent, trackId)))
      .toEqual([
        { start: 0, length: 3 },
        { start: 3, length: 5 },
      ]);
  }
  await expect(page.locator('.clip[data-selected="true"]')).toHaveCount(4);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 Ctrl+D duplicates the selected clip right after it (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  const before = await project(agent);

  await clipEl(page, clipId).click({ position: { x: 10, y: 20 } });
  await page.keyboard.press("Control+d");
  await expect
    .poll(async () => placement(await clipsOf(agent, trackId)))
    .toEqual([
      { start: 4, length: 4 },
      { start: 8, length: 4 },
    ]);
  const [source, copy] = await clipsOf(agent, trackId);
  expect(copy?.id).not.toBe(clipId);
  expect(copy?.notesHash).toBe(source?.notesHash);
  // The copy is selected, so Ctrl+D again would continue the row.
  await expect(clipEl(page, copy?.id ?? "")).toHaveAttribute("data-selected", "true");
  await expect(clipEl(page, clipId)).toHaveAttribute("data-selected", "false");

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 Ctrl+E splits the selected clip at the clicked position (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  const before = await project(agent);

  // Click at beat 6.4 (song position): the split position snaps to the 1/8 grid, 6.5.
  const at = await pointAt(page, trackId, 6.4);
  await page.mouse.click(at.x, at.y);
  await page.keyboard.press("Control+e");
  await expect
    .poll(async () => placement(await clipsOf(agent, trackId)))
    .toEqual([
      { start: 4, length: 2.5 },
      { start: 6.5, length: 1.5 },
    ]);
  const [first] = await clipsOf(agent, trackId);
  expect(first?.id).toBe(clipId);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 dragging a clip onto another MIDI track moves it there (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId: from, clipId } = await midiTrackWithClip(agent, 4, 4, "Keys");
  const { track: audio } = await agent.call("track.create", { kind: "audio", name: "Drums" });
  const { track: to } = await agent.call("track.create", { kind: "midi", name: "Bass" });
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  const before = await project(agent);

  // Through the audio track (cannot take a MIDI clip) down to the second MIDI track, 4 beats later.
  const start = await pointAt(page, from, 5);
  const viaAudio = await pointAt(page, audio.id, 7);
  const target = await pointAt(page, to.id, 9);
  await page.mouse.move(start.x, start.y);
  await page.mouse.down();
  await page.mouse.move(viaAudio.x, viaAudio.y, { steps: 5 });
  // While dragging, a ghost previews the clip on the lane under the pointer.
  await expect(page.getByTestId("clip-ghost")).toHaveCount(1);
  await page.mouse.move(target.x, target.y, { steps: 5 });
  const ghost = await boxOf(page.getByTestId("clip-ghost"));
  const targetLane = await boxOf(lane(page, to.id));
  expect(ghost.y).toBeGreaterThanOrEqual(targetLane.y);
  expect(ghost.y + ghost.height).toBeLessThanOrEqual(targetLane.y + targetLane.height);
  await page.screenshot({ path: "test-results/T-028-drag-to-track.png" });
  await page.mouse.up();

  await expect.poll(async () => placement(await clipsOf(agent, to.id))).toEqual([{ start: 8, length: 4 }]);
  expect(await clipsOf(agent, from)).toEqual([]);
  expect((await clipsOf(agent, to.id))[0]?.id).toBe(clipId);
  await expect(lane(page, to.id).locator(`[data-clip-id="${clipId}"]`)).toHaveCount(1);

  await expectOneUndoRestores(agent, before);
});

test("T-028 AC1 AC3 dragging one of several selected clips moves them all by the same amount (one undo step)", async ({
  page,
  agent,
}) => {
  // Touching clips: the move must not make them overlap each other on the way.
  const { trackId, clipId: a } = await midiTrackWithClip(agent, 0, 4);
  const { clip: b } = await agent.call("clip.createMidi", { trackId, start: 4, length: 4 });
  await openUi(page);
  const before = await project(agent);
  await clipEl(page, a).click({ position: { x: 10, y: 20 } });
  await clipEl(page, b.id).click({ position: { x: 10, y: 20 }, modifiers: ["Shift"] });

  await drag(page, await pointAt(page, trackId, 1), await pointAt(page, trackId, 3));
  await expect
    .poll(async () => placement(await clipsOf(agent, trackId)))
    .toEqual([
      { start: 2, length: 4 },
      { start: 6, length: 4 },
    ]);
  // Both stay selected after the drag.
  for (const id of [a, b.id]) await expect(clipEl(page, id)).toHaveAttribute("data-selected", "true");

  await expectOneUndoRestores(agent, before);
});

/** Absolute song positions (clip start + note start) and pitches of a clip's notes. */
async function notesAt(agent: EngineClient, clip: Clip): Promise<{ pitch: number; beat: number }[]> {
  const { notes } = await agent.call("notes.list", { clipId: clip.id });
  return notes.map((note) => ({ pitch: note.pitch, beat: clip.start + note.start }));
}

/** Drags the left edge of a clip by `beats` (positive: to the right). */
async function dragStartEdge(page: Page, clipId: string, beats: number): Promise<void> {
  const box = await boxOf(clipEl(page, clipId).getByTestId("clip-resize-start"));
  const from = { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  await drag(page, from, { x: from.x + beats * (await pixelsPerBeat(page)), y: from.y });
}

test("T-028 AC1 AC3 dragging a MIDI clip's left edge right trims it, notes keep their song position (one undo step)", async ({
  page,
  agent,
}) => {
  // Notes at song beats 4 (pitch 60) and 6.5 (pitch 64).
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  const before = await project(agent);

  // 4 + 1.1 snaps to 5 on the 1/8 grid; the end stays at 8.
  await dragStartEdge(page, clipId, 1.1);
  await expect.poll(async () => placement(await clipsOf(agent, trackId))).toEqual([{ start: 5, length: 3 }]);
  const [trimmed] = await clipsOf(agent, trackId);
  if (trimmed === undefined) throw new Error("clip missing");
  expect(trimmed.id).toBe(clipId);
  // The note before the new start is gone; the other one still plays at song beat 6.5.
  expect(await notesAt(agent, trimmed)).toEqual([{ pitch: 64, beat: 6.5 }]);
  await expect(clipEl(page, clipId)).toHaveAttribute("data-start", "5");

  await expectOneSetStartUndoRestores(agent, before);
});

test("T-028 AC1 AC3 dragging a MIDI clip's left edge left extends it, notes keep their song position (one undo step)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  const before = await project(agent);

  // 4 - 2.1 snaps to 2.
  await dragStartEdge(page, clipId, -2.1);
  await expect.poll(async () => placement(await clipsOf(agent, trackId))).toEqual([{ start: 2, length: 6 }]);
  const [extended] = await clipsOf(agent, trackId);
  if (extended === undefined) throw new Error("clip missing");
  expect(await notesAt(agent, extended)).toEqual([
    { pitch: 60, beat: 4 },
    { pitch: 64, beat: 6.5 },
  ]);

  await expectOneSetStartUndoRestores(agent, before);
});

/** A MIDI clip at 4..6 whose note at song beat 6.5 (pitch 64) lies past the clip end (hidden). */
async function midiClipWithHiddenNote(agent: EngineClient): Promise<{ trackId: string; clipId: string }> {
  const created = await midiTrackWithClip(agent, 4, 4);
  await agent.call("clip.resize", { clipId: created.clipId, length: 2 });
  return created;
}

test("T-028 AC1 AC3 extending a MIDI clip's left edge keeps a hidden note hidden at its song position (one clip.setStart)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiClipWithHiddenNote(agent);
  await openUi(page);
  await expect(clipEl(page, clipId)).toHaveAttribute("data-length", "2");
  const before = await project(agent);

  // 4 - 2.1 snaps to 2; the end stays at 6.
  await dragStartEdge(page, clipId, -2.1);
  await expect.poll(async () => placement(await clipsOf(agent, trackId))).toEqual([{ start: 2, length: 4 }]);
  const [extended] = await clipsOf(agent, trackId);
  if (extended === undefined) throw new Error("clip missing");
  expect(await notesAt(agent, extended)).toEqual([
    { pitch: 60, beat: 4 },
    { pitch: 64, beat: 6.5 },
  ]);
  // Still past the clip end (6), so still not played; it would play at 6.5 if the clip were made longer.
  const { notes } = await agent.call("notes.list", { clipId });
  expect(notes.find((note) => note.pitch === 64)?.start).toBe(4.5);

  await expectOneSetStartUndoRestores(agent, before);
});

test("T-028 AC1 AC3 trimming a MIDI clip's left edge keeps a hidden note at its song position (one clip.setStart)", async ({
  page,
  agent,
}) => {
  const { trackId, clipId } = await midiClipWithHiddenNote(agent);
  await openUi(page);
  await expect(clipEl(page, clipId)).toHaveAttribute("data-length", "2");
  const before = await project(agent);

  // 4 + 1.1 snaps to 5; the end stays at 6. The note at 4 is removed, the hidden one keeps song beat 6.5.
  await dragStartEdge(page, clipId, 1.1);
  await expect.poll(async () => placement(await clipsOf(agent, trackId))).toEqual([{ start: 5, length: 1 }]);
  const [trimmed] = await clipsOf(agent, trackId);
  if (trimmed === undefined) throw new Error("clip missing");
  expect(await notesAt(agent, trimmed)).toEqual([{ pitch: 64, beat: 6.5 }]);

  await expectOneSetStartUndoRestores(agent, before);
});

test("T-028 a narrow clip can still be moved (its resize handles leave the middle free)", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start: 4, length: 0.5 });
  await openUi(page);
  const box = await boxOf(clipEl(page, clip.id));
  expect(box.width).toBeLessThan(12); // narrower than two full-size handles
  const before = await project(agent);

  const from = { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  await drag(page, from, { x: from.x + 2 * (await pixelsPerBeat(page)), y: from.y });
  await expect
    .poll(async () => placement(await clipsOf(agent, track.id)))
    .toEqual([{ start: 6, length: 0.5 }]);

  await expectOneUndoRestores(agent, before);
});

test("T-028 a drag is cancelled when a move arrives without a pressed button (released outside the window)", async ({
  page,
  agent,
}) => {
  const { clipId } = await midiTrackWithClip(agent, 4, 4);
  await openUi(page);
  await expect(clipEl(page, clipId)).toBeVisible();
  // Remember the pointer id of the press, to send a move of the same pointer.
  await page.evaluate(() => {
    window.addEventListener("pointerdown", (event) => {
      (window as unknown as { lastPointerId: number }).lastPointerId = event.pointerId;
    });
  });
  const before = await project(agent);

  const box = await boxOf(clipEl(page, clipId));
  const from = { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(from.x + 40, from.y, { steps: 4 });
  await expect(page.getByTestId("clip-ghost")).toHaveCount(1);

  // The button was released where the page did not see it: the next move has no button pressed.
  await page.evaluate(
    ({ x, y }) => {
      const pointerId = (window as unknown as { lastPointerId: number }).lastPointerId;
      window.dispatchEvent(
        new PointerEvent("pointermove", { pointerId, clientX: x, clientY: y, buttons: 0 }),
      );
    },
    { x: from.x + 80, y: from.y },
  );
  await expect(page.getByTestId("clip-ghost")).toHaveCount(0);
  await page.mouse.up();
  await page.waitForTimeout(200);
  expect(await project(agent)).toEqual(before);
});

test("T-028 clip shortcuts ignore keys pressed inside the piano roll", async ({ page, agent }) => {
  const { trackId, clipId } = await midiTrackWithClip(agent, 0, 4);
  await openUi(page);
  await clipEl(page, clipId).dblclick({ position: { x: 20, y: 30 } });
  const roll = page.getByTestId("pianoroll");
  await expect(roll).toBeVisible();
  await expect(clipEl(page, clipId)).toHaveAttribute("data-selected", "true");
  const before = await project(agent);

  // Focus inside the piano roll: Delete, Ctrl+D and Ctrl+E belong to it, not to the selected clip.
  await roll.getByRole("button").first().focus();
  for (const key of ["Delete", "Backspace", "Control+d", "Control+e"]) await page.keyboard.press(key);
  await page.waitForTimeout(200);
  expect(await project(agent)).toEqual(before);
  expect(await clipsOf(agent, trackId)).toHaveLength(1);
});

/** A 1 s mono 16-bit silent WAV file (2 beats at 120 BPM). */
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

async function audioTrackWithClip(
  agent: EngineClient,
  folder: string,
): Promise<{ trackId: string; clip: Clip }> {
  const file = join(folder, "silence.wav");
  silentWav(file);
  const { track } = await agent.call("track.create", { kind: "audio", name: "Vox" });
  const { clip } = await agent.call("clip.importAudio", { trackId: track.id, filePath: file, start: 4 });
  return { trackId: track.id, clip };
}

const audioPlacement = (clips: readonly Clip[]) =>
  clips.map(({ start, length, offset }) => ({ start, length, offset }));

test("T-028 AC1 AC3 dragging an audio clip's left edge right trims it, audio keeps its song position (one undo step)", async ({
  page,
  agent,
}) => {
  const folder = mkdtempSync(join(tmpdir(), "vibe-t028-"));
  try {
    const { trackId, clip } = await audioTrackWithClip(agent, folder);
    await openUi(page);
    await expect(clipEl(page, clip.id)).toBeVisible();
    const before = await project(agent);

    // 4 + 0.6 snaps to 4.5: the file now starts playing 0.5 beats in, at song beat 4.5 as before.
    await dragStartEdge(page, clip.id, 0.6);
    await expect
      .poll(async () => audioPlacement(await clipsOf(agent, trackId)))
      .toEqual([{ start: 4.5, length: 1.5, offset: 0.5 }]);

    await expectOneSetStartUndoRestores(agent, before);
  } finally {
    rmSync(folder, { recursive: true, force: true });
  }
});

test("T-028 AC1 AC3 dragging an audio clip's left edge left extends it, but not before the file start (one undo step)", async ({
  page,
  agent,
}) => {
  const folder = mkdtempSync(join(tmpdir(), "vibe-t028-"));
  try {
    const { trackId, clip } = await audioTrackWithClip(agent, folder);
    // Trimmed by 1 beat: plays file beats 1..2 at song beats 4..5.
    await agent.call("clip.setOffset", { clipId: clip.id, offset: 1 });
    await openUi(page);
    await expect(clipEl(page, clip.id)).toHaveAttribute("data-length", "1");
    const before = await project(agent);

    // Dragged 3 beats left, the start stops at the file start: song beat 3, offset 0.
    await dragStartEdge(page, clip.id, -3);
    await expect
      .poll(async () => audioPlacement(await clipsOf(agent, trackId)))
      .toEqual([{ start: 3, length: 2, offset: 0 }]);

    await expectOneSetStartUndoRestores(agent, before);
  } finally {
    rmSync(folder, { recursive: true, force: true });
  }
});
