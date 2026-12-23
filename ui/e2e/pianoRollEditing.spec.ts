// T-031: piano roll editing. Every gesture is checked through the engine (notes.list), since all edits go
// through notes.* commands; AC2 checks that a whole group move is one undo step (edit.undo).
import type { Locator, Page } from "@playwright/test";
import type { Note, NoteInput } from "@vibe-daw/schema";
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

const arrangementClip = (page: Page, clipId: string): Locator =>
  page.locator(`[data-testid="clip"][data-clip-id="${clipId}"]`);
const pianoNote = (page: Page, noteId: string): Locator =>
  page.locator(`[data-testid="pianoroll-note"][data-note-id="${noteId}"]`);

interface Setup {
  clipId: string;
  clipStart: number;
  noteIds: readonly string[];
}

/** A MIDI track with one clip (`length` beats at `start`) holding `notes`, opened in the piano roll. */
async function openClipWithNotes(
  page: Page,
  agent: EngineClient,
  notes: NoteInput[],
  { start = 0, length = 8 }: { start?: number; length?: number } = {},
): Promise<Setup> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start, length, name: "Riff" });
  const { noteIds } = await agent.call("notes.add", { clipId: clip.id, notes });
  await openUi(page);
  await arrangementClip(page, clip.id).dblclick();
  await expect(page.getByTestId("pianoroll-scroll")).toHaveAttribute("data-opened", "true");
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(notes.length);
  return { clipId: clip.id, clipStart: start, noteIds };
}

interface Geometry {
  grid: Box;
  pixelsPerBeat: number;
  rowHeight: number;
  rangeStart: number;
  snapStep: number;
}

async function geometry(page: Page): Promise<Geometry> {
  const scroll = page.getByTestId("pianoroll-scroll");
  const number = async (name: string): Promise<number> => Number(await scroll.getAttribute(name));
  return {
    grid: await boxOf(page.getByTestId("pianoroll-grid")),
    pixelsPerBeat: await number("data-pixels-per-beat"),
    rowHeight: await number("data-row-height"),
    rangeStart: await number("data-range-start"),
    snapStep: await number("data-snap-step"),
  };
}

/** Page point of a song beat (x) in the middle of a pitch row (y). */
function pointAt(g: Geometry, songBeat: number, pitch: number): { x: number; y: number } {
  return {
    x: g.grid.x + (songBeat - g.rangeStart) * g.pixelsPerBeat,
    y: g.grid.y + (127 - pitch + 0.5) * g.rowHeight,
  };
}

async function drag(page: Page, from: { x: number; y: number }, to: { x: number; y: number }): Promise<void> {
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 8 });
  await page.mouse.up();
}

async function listNotes(agent: EngineClient, clipId: string): Promise<readonly Note[]> {
  return (await agent.call("notes.list", { clipId })).notes;
}

/** Notes reduced to the fields an edit changes, sorted like notes.list. */
function shape(notes: readonly Note[]): Omit<Note, "muted">[] {
  return notes.map(({ id, pitch, start, length, velocity }) => ({ id, pitch, start, length, velocity }));
}

const editor = (page: Page): Locator => page.getByRole("group", { name: "Note editor" });

test("T-031 AC1 draw mode: a click adds a note of the grid length in the clicked grid cell", async ({
  page,
  agent,
}) => {
  const { clipId, clipStart } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 1 }], {
    start: 4,
  });
  await page.getByTestId("pianoroll-draw").click();
  await expect(page.getByTestId("pianoroll-draw")).toHaveAttribute("aria-pressed", "true");
  const g = await geometry(page);
  expect(g.snapStep).toBeGreaterThan(0);
  // Click 2.3 beats into the clip on the D4 row: the note starts at the grid line at or before the click.
  const click = pointAt(g, clipStart + 2.3, 62);
  await page.mouse.click(click.x, click.y);
  const expectedStart = Math.floor(2.3 / g.snapStep) * g.snapStep;
  await expect
    .poll(async () => (await listNotes(agent, clipId)).find((note) => note.pitch === 62) ?? null)
    .toMatchObject({ pitch: 62, start: expectedStart, length: g.snapStep, velocity: 100 });
  expect(await listNotes(agent, clipId)).toHaveLength(2);
});

test("T-031 AC1 click selects a note and Delete removes it", async ({ page, agent }) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 62, start: 1, length: 1 },
  ]);
  const [first, second] = noteIds;
  await pianoNote(page, first ?? "").click({ position: { x: 4, y: 3 } });
  await expect(pianoNote(page, first ?? "")).toHaveAttribute("data-selected", "true");
  await expect(pianoNote(page, second ?? "")).toHaveAttribute("data-selected", "false");
  await expect(editor(page)).toBeFocused();
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await listNotes(agent, clipId)).map((note) => note.id)).toEqual([second]);
});

test("T-031 AC1 box selection selects the notes inside the rectangle", async ({ page, agent }) => {
  const { clipId, clipStart, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 62, start: 1, length: 1 },
    { pitch: 64, start: 4, length: 1 },
  ]);
  const g = await geometry(page);
  // From above-left of D4 at beat 0.5 down to below C4 at beat 2.5: covers the first two notes only.
  await drag(page, pointAt(g, clipStart + 2.5, 63), pointAt(g, clipStart + 0.5, 59));
  await expect(page.locator('[data-testid="pianoroll-note"][data-selected="true"]')).toHaveCount(2);
  await page.keyboard.press("Delete");
  await expect
    .poll(async () => (await listNotes(agent, clipId)).map((note) => note.id))
    .toEqual([noteIds[2]]);
});

test("T-031 AC1 Ctrl+A selects all notes (Delete removes them)", async ({ page, agent }) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 62, start: 1, length: 1 },
    { pitch: 64, start: 2, length: 1 },
  ]);
  await editor(page).focus();
  await page.keyboard.press("Control+a");
  await expect(page.locator('[data-testid="pianoroll-note"][data-selected="true"]')).toHaveCount(
    noteIds.length,
  );
  await page.keyboard.press("Delete");
  await expect.poll(async () => (await listNotes(agent, clipId)).length).toBe(0);
});

test("T-031 AC1 dragging a note moves it in time and pitch (snapped to the grid)", async ({
  page,
  agent,
}) => {
  const { clipId, clipStart, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 1, length: 1 },
    { pitch: 64, start: 0, length: 1 },
  ]);
  const g = await geometry(page);
  // Grab the note a quarter beat in and drop it 1.05 beats later and two rows higher.
  const from = pointAt(g, clipStart + 1.25, 60);
  await drag(page, from, { x: from.x + 1.05 * g.pixelsPerBeat, y: from.y - 2 * g.rowHeight });
  await expect
    .poll(async () => (await listNotes(agent, clipId)).find((note) => note.id === noteIds[0]) ?? null)
    .toMatchObject({ pitch: 62, start: 2, length: 1 });
  // The other note did not move.
  expect((await listNotes(agent, clipId)).find((note) => note.id === noteIds[1])).toMatchObject({
    pitch: 64,
    start: 0,
  });
});

test("T-031 AC1 dragging a note's right edge resizes it", async ({ page, agent }) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 1, length: 1 }]);
  const g = await geometry(page);
  const edge = await boxOf(page.getByTestId("pianoroll-note-edge"));
  const from = { x: edge.x + edge.width / 2, y: edge.y + edge.height / 2 };
  await drag(page, from, { x: from.x + 1.5 * g.pixelsPerBeat, y: from.y });
  await expect
    .poll(async () => (await listNotes(agent, clipId)).find((note) => note.id === noteIds[0]) ?? null)
    .toMatchObject({ pitch: 60, start: 1, length: 2.5 });
});

test("T-031 AC1 arrow keys move the selection by one grid step or semitone (Shift = octave)", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 1, length: 1 }]);
  const id = noteIds[0] ?? "";
  const g = await geometry(page);
  await pianoNote(page, id).click({ position: { x: 4, y: 3 } });
  const expectNote = async (pitch: number, start: number): Promise<void> => {
    await expect
      .poll(async () => (await listNotes(agent, clipId))[0] ?? null)
      .toMatchObject({ id, pitch, start });
    await expect(pianoNote(page, id)).toHaveAttribute("data-start", String(start));
    await expect(pianoNote(page, id)).toHaveAttribute("data-pitch", String(pitch));
  };
  await page.keyboard.press("ArrowRight");
  await expectNote(60, 1 + g.snapStep);
  await page.keyboard.press("ArrowUp");
  await expectNote(61, 1 + g.snapStep);
  await page.keyboard.press("Shift+ArrowUp");
  await expectNote(73, 1 + g.snapStep);
  await page.keyboard.press("ArrowDown");
  await expectNote(72, 1 + g.snapStep);
  await page.keyboard.press("ArrowLeft");
  await page.keyboard.press("ArrowLeft");
  await expectNote(72, 1 - g.snapStep);
});

test("T-031 AC1 the Quantize button snaps all notes to the grid when nothing is selected", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0.1, length: 1 },
    { pitch: 62, start: 1.13, length: 0.5 },
  ]);
  const g = await geometry(page);
  expect(g.snapStep).toBe(0.25);
  await page.getByTestId("pianoroll-quantize").click();
  await expect
    .poll(async () =>
      (await listNotes(agent, clipId)).map(({ pitch, start, length }) => ({ pitch, start, length })),
    )
    .toEqual([
      { pitch: 60, start: 0, length: 1 },
      { pitch: 62, start: 1.25, length: 0.5 },
    ]);
});

test("T-031 AC1 Ctrl+U quantizes only the selected notes", async ({ page, agent }) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0.1, length: 1 },
    { pitch: 62, start: 1.13, length: 0.5 },
  ]);
  const g = await geometry(page);
  expect(g.snapStep).toBe(0.25);
  await pianoNote(page, noteIds[1] ?? "").click({ position: { x: 4, y: 3 } });
  await page.keyboard.press("Control+u");
  await expect
    .poll(async () => (await listNotes(agent, clipId)).map(({ id, start }) => ({ id, start })))
    .toEqual([
      { id: noteIds[0], start: 0.1 },
      { id: noteIds[1], start: 1.25 },
    ]);
});

test("T-031 AC2 moving 3 selected notes up one octave is a single undo step", async ({ page, agent }) => {
  const { clipId, clipStart } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1, velocity: 90 },
    { pitch: 64, start: 1, length: 1, velocity: 80 },
    { pitch: 67, start: 2, length: 1, velocity: 70 },
  ]);
  const before = shape(await listNotes(agent, clipId));
  await editor(page).focus();
  await page.keyboard.press("Control+a");
  const g = await geometry(page);
  const from = pointAt(g, clipStart + 0.5, 60);
  await drag(page, from, { x: from.x, y: from.y - 12 * g.rowHeight });
  const raised = before.map((note) => ({ ...note, pitch: note.pitch + 12 }));
  await expect.poll(async () => shape(await listNotes(agent, clipId))).toEqual(raised);

  await agent.call("edit.undo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(before);
  await agent.call("edit.redo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(raised);
});

test("T-031 AC2 Shift+Up on 3 selected notes is a single undo step", async ({ page, agent }) => {
  const { clipId } = await openClipWithNotes(page, agent, [
    { pitch: 48, start: 0, length: 1 },
    { pitch: 52, start: 1, length: 1 },
    { pitch: 55, start: 2, length: 1 },
  ]);
  const before = shape(await listNotes(agent, clipId));
  await editor(page).focus();
  await page.keyboard.press("Control+a");
  await page.keyboard.press("Shift+ArrowUp");
  const raised = before.map((note) => ({ ...note, pitch: note.pitch + 12 }));
  await expect.poll(async () => shape(await listNotes(agent, clipId))).toEqual(raised);
  await agent.call("edit.undo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(before);
});

test("T-031 AC3 velocity lane drag sets the velocity to the value under the pointer (±2)", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1, velocity: 100 },
    { pitch: 62, start: 2, length: 1, velocity: 64 },
  ]);
  const lane = await boxOf(page.getByTestId("pianoroll-velocity-lane"));
  const bar = await boxOf(
    page.locator(`[data-testid="pianoroll-velocity-bar"][data-note-id="${noteIds[0] ?? ""}"]`),
  );
  const x = bar.x + bar.width / 2;
  // Press on the bar's top and drag to a fraction of the lane height (velocity 127 at the top, 1 at the
  // bottom), including points near the bottom and the top where a wrong lane height shows most.
  for (const fraction of [0.7, 0.1, 0.9, 0.95, 0.03]) {
    const y = lane.y + lane.height * fraction;
    await drag(page, { x, y: bar.y + 1 }, { x, y });
    const expected = 127 * (1 - fraction);
    await expect
      .poll(async () => {
        const velocity =
          (await listNotes(agent, clipId)).find((note) => note.id === noteIds[0])?.velocity ?? 0;
        return Math.abs(velocity - expected);
      })
      .toBeLessThanOrEqual(2);
  }
  // The other note keeps its velocity.
  expect((await listNotes(agent, clipId)).find((note) => note.id === noteIds[1])?.velocity).toBe(64);
  // The other note's bar is as tall as its velocity in the lane (64 / 127 of the lane height, ±1 px).
  const other = await boxOf(
    page.locator(`[data-testid="pianoroll-velocity-bar"][data-note-id="${noteIds[1] ?? ""}"]`),
  );
  expect(Math.abs(other.height - (64 / 127) * lane.height)).toBeLessThanOrEqual(1);
  expect(Math.abs(other.y + other.height - (lane.y + lane.height))).toBeLessThanOrEqual(1);
});

test("T-031 a focused MIDI clip opens with Enter; notes have accessible labels", async ({ page, agent }) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { clip } = await agent.call("clip.createMidi", {
    trackId: track.id,
    start: 0,
    length: 4,
    name: "Bass",
  });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [{ pitch: 60, start: 1.5, length: 1, velocity: 90 }],
  });
  await openUi(page);
  await arrangementClip(page, clip.id).focus();
  await page.keyboard.press("Enter");
  await expect(page.getByTestId("pianoroll")).toHaveAttribute("data-clip-id", clip.id);
  await expect(editor(page)).toBeFocused();
  const note = page.getByRole("option", { name: "C4, start beat 1.5, length 1 beat, velocity 90" });
  await expect(note).toBeVisible();
  await page.keyboard.press("Control+a");
  await expect(note).toHaveAttribute("aria-selected", "true");
});

test("T-031 note shortcuts only act while the note editor has focus (not in the tempo field or the arrangement)", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 1 }]);
  await pianoNote(page, noteIds[0] ?? "").click({ position: { x: 4, y: 3 } });
  await expect(pianoNote(page, noteIds[0] ?? "")).toHaveAttribute("data-selected", "true");
  // Focus in the tempo field (a text field outside the note editor): Delete and arrows do not reach the
  // note shortcuts, although notes are selected.
  const tempo = page.getByRole("textbox", { name: /tempo/i });
  await tempo.focus();
  await page.keyboard.press("Delete");
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("Escape");
  // Focus outside the piano roll (arrangement): note shortcuts do not edit notes there either. Opening the clip
  // selected it in the arrangement, and Delete on a selected clip deletes it (T-028), so first click an empty
  // spot of the lane (right of the clip), which clears the clip selection and moves focus out of the editor.
  const clip = arrangementClip(page, clipId);
  await expect(clip).toHaveAttribute("data-selected", "true");
  const clipBox = await boxOf(clip);
  const laneBox = await boxOf(page.locator('[data-testid^="lane-"]').first());
  const emptyX = clipBox.x + clipBox.width + 40;
  expect(emptyX).toBeLessThan(laneBox.x + laneBox.width);
  await page.mouse.click(emptyX, laneBox.y + laneBox.height / 2);
  await expect(clip).toHaveAttribute("data-selected", "false");
  await expect(editor(page)).not.toBeFocused();
  for (const key of ["Delete", "Backspace", "ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight", "Control+a"]) {
    await page.keyboard.press(key);
  }
  await page.waitForTimeout(200);
  expect(shape(await listNotes(agent, clipId))).toEqual([
    { id: noteIds[0], pitch: 60, start: 0, length: 1, velocity: 100 },
  ]);
  // The clip is still there and still open in the piano roll.
  const project = await agent.call("project.get", {});
  expect(project.tracks.flatMap((track) => track.clips).map((c) => c.id)).toEqual([clipId]);
  await expect(page.getByTestId("pianoroll")).toHaveAttribute("data-clip-id", clipId);
});

test("T-031 the focused note editor consumes clip shortcuts: Delete with no notes selected keeps the clip", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 1 }]);
  await editor(page).focus();
  await expect(page.locator('[data-testid="pianoroll-note"][data-selected="true"]')).toHaveCount(0);
  // Window listeners (where the arrangement handles its clip shortcuts) must not see these keys.
  await page.evaluate(() => {
    const seen: string[] = [];
    (window as unknown as { seenKeys: string[] }).seenKeys = seen;
    window.addEventListener("keydown", (event) => {
      if (event.key === "Control") return; // the modifier's own key press is not a shortcut
      seen.push(`${event.ctrlKey ? "Control+" : ""}${event.key}`);
    });
  });
  for (const key of ["Delete", "Backspace", "Control+d", "Control+e"]) await page.keyboard.press(key);
  await page.waitForTimeout(200);
  expect(await page.evaluate(() => (window as unknown as { seenKeys: string[] }).seenKeys)).toEqual([]);
  const project = await agent.call("project.get", {});
  const clips = project.tracks.flatMap((track) => track.clips);
  expect(clips.map((clip) => clip.id)).toEqual([clipId]);
  expect(await listNotes(agent, clipId)).toHaveLength(1);
  await expect(page.getByTestId("pianoroll")).toHaveAttribute("data-clip-id", clipId);
});

test("T-031 a keyboard open focuses the note editor once, not on later double-click opens", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { clip: first } = await agent.call("clip.createMidi", { trackId: track.id, start: 0, length: 4 });
  const { clip: second } = await agent.call("clip.createMidi", { trackId: track.id, start: 8, length: 4 });
  await openUi(page);
  await arrangementClip(page, first.id).focus();
  await page.keyboard.press("Enter");
  await expect(editor(page)).toBeFocused();
  await page.getByRole("button", { name: "Close clip" }).click();
  await expect(page.getByTestId("pianoroll")).toHaveCount(0);
  await arrangementClip(page, second.id).dblclick();
  await expect(page.getByTestId("pianoroll")).toHaveAttribute("data-clip-id", second.id);
  await expect(page.getByTestId("pianoroll-scroll")).toHaveAttribute("data-opened", "true");
  await expect(editor(page)).not.toBeFocused();
});
