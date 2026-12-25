// T-173 AC2: copy, cut, paste, duplicate and Ctrl+drag in the piano roll. Results are read from the engine
// (notes.list), and the number of undo steps by undoing.
import type { Page } from "@playwright/test";
import type { Clip, Note, NoteInput } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, test } from "./fixtures";
import {
  type Geometry,
  type Setup,
  arrangementClip,
  drag,
  editor,
  expectSpans,
  geometry,
  holdableMessages,
  listNotes,
  openClipWithNotes,
  pianoNote,
  pointAt,
  saveScreenshot,
  selectedIds,
  spans,
  undoSteps,
} from "./pianoRollHelpers";

/** Different velocities, a muted note, a chord and a gap. */
const RIFF: NoteInput[] = [
  { pitch: 60, start: 1, length: 0.5, velocity: 30 },
  { pitch: 64, start: 1, length: 1, velocity: 127, muted: true },
  { pitch: 67, start: 2.25, length: 0.75, velocity: 90 },
];

type Content = Omit<Note, "id">;
const content = async (agent: EngineClient, clipId: string): Promise<Content[]> =>
  (await listNotes(agent, clipId)).map(({ pitch, start, length, velocity, muted }) => ({
    pitch,
    start,
    length,
    velocity,
    muted,
  }));
const byStart = (a: Content, b: Content): number => a.start - b.start || a.pitch - b.pitch;
/** RIFF as notes.list shows it, moved. */
const riffAt = (beats: number, semitones = 0): Content[] =>
  RIFF.map(({ pitch, start, length, velocity = 100, muted = false }) => ({
    pitch: pitch + semitones,
    start: start + beats,
    length,
    velocity,
    muted,
  }));
const expectContent = (agent: EngineClient, clipId: string, ...groups: Content[][]): Promise<void> =>
  expect.poll(() => content(agent, clipId)).toEqual(groups.flat().sort(byStart));
/** The selected notes are exactly those of the clip that are not in `old`. */
const expectNewSelected = (
  page: Page,
  agent: EngineClient,
  clipId: string,
  old: readonly string[],
): Promise<void> =>
  expect
    .poll(async () => {
      const added = (await listNotes(agent, clipId)).map(({ id }) => id).filter((id) => !old.includes(id));
      return added.length > 0 && (await selectedIds(page)).sort().join() === added.sort().join();
    })
    .toBe(true);

const click = async (page: Page, g: Geometry, songBeat: number, pitch: number): Promise<void> => {
  const at = pointAt(g, songBeat, pitch);
  await page.mouse.click(at.x, at.y);
};
/** Clicks empty space and waits until the marker is at `beat` of the clip. */
async function clickPastePlace(
  page: Page,
  g: Geometry,
  songBeat: number,
  beat: number,
  pitch = 62,
): Promise<void> {
  await click(page, g, songBeat, pitch);
  await expect(page.getByTestId("pianoroll-paste-marker")).toHaveAttribute("data-beat", String(beat));
}

async function selectAll(page: Page, count: number): Promise<void> {
  await editor(page).focus();
  await page.keyboard.press("Control+a");
  await expect.poll(async () => (await selectedIds(page)).length).toBe(count);
}

/** Moves the stopped playhead and waits until the page shows it. */
async function setPlayhead(page: Page, agent: EngineClient, position: number): Promise<void> {
  await agent.call("transport.setPosition", { position });
  await expect(page.getByTestId("playhead").first()).toHaveAttribute("data-position", String(position));
}

/** A second MIDI track with an empty clip. */
async function otherClip(agent: EngineClient, start: number, length = 8): Promise<Clip> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Other" });
  return (await agent.call("clip.createMidi", { trackId: track.id, start, length, name: "Other" })).clip;
}

async function openOther(page: Page, clipId: string): Promise<Geometry> {
  await arrangementClip(page, clipId).dblclick();
  await expect(page.getByTestId("pianoroll")).toHaveAttribute("data-clip-id", clipId);
  await expect(page.getByTestId("pianoroll-scroll")).toHaveAttribute("data-opened", "true");
  return geometry(page);
}

const openRiff = (page: Page, agent: EngineClient, length = 8): Promise<Setup> =>
  openClipWithNotes(page, agent, RIFF, { length });

test("T-173 AC2 copy in one clip and paste in one of another track keeps distances, velocity and mute", async ({
  page,
  agent,
}) => {
  const { clipId } = await openRiff(page, agent);
  const other = await otherClip(agent, 12);
  await expect(arrangementClip(page, other.id)).toBeVisible();
  const steps = await undoSteps(agent);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
  await selectAll(page, 3);
  await page.keyboard.press("Control+c");

  const g = await openOther(page, other.id);
  await clickPastePlace(page, g, 12 + 4.6, 4.5);
  await page.keyboard.press("Control+v");
  // The first note is at the clicked grid line, the others keep their distance.
  await expectContent(agent, other.id, riffAt(3.5));
  await expectNewSelected(page, agent, other.id, []);
  await expectContent(agent, clipId, riffAt(0));
  await saveScreenshot(page, "T-173", "pasted");
  expect(await undoSteps(agent)).toBe(steps + 1);
});

test("T-173 AC2 cut is one undo step, and the notes can be pasted at once", async ({ page, agent }) => {
  const { clipId } = await openRiff(page, agent);
  const g = await geometry(page);
  await clickPastePlace(page, g, 1.1, 1);
  await selectAll(page, 3);
  await page.keyboard.press("Control+x");
  await expectSpans(agent, clipId, []);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(0);
  await agent.call("edit.undo", {});
  await expectContent(agent, clipId, riffAt(0));
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);

  // Without waiting for the engine, in the place of the cut notes.
  await selectAll(page, 3);
  await page.keyboard.press("Control+x");
  await page.keyboard.press("Control+v");
  await expectContent(agent, clipId, riffAt(0));
  await expectNewSelected(page, agent, clipId, []);
  await expect(page.getByTestId("pianoroll-notice")).toHaveText("");
  // The track, the clip, its notes, the cut and the paste.
  expect(await undoSteps(agent)).toBe(5);
});

test("T-173 AC2 duplicate puts the copy right after the selection, in one undo step", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openRiff(page, agent);
  await selectAll(page, 3);
  await page.keyboard.press("Control+d");
  await expectContent(agent, clipId, riffAt(0), riffAt(2));
  await expectNewSelected(page, agent, clipId, noteIds);
  // The clip itself was not duplicated.
  await expect(page.getByTestId("clip")).toHaveCount(1);
  expect(await undoSteps(agent)).toBe(4);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(6);
});

test("T-173 AC2 duplicate again continues after the copies; a gap up to the grid line stays", async ({
  page,
  agent,
}) => {
  // Ends at 1.9: the copy starts at the next 1/16 line, not at 1.9.
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 1, length: 0.9 }]);
  await selectAll(page, 1);
  for (const count of [2, 3]) {
    await page.keyboard.press("Control+d");
    await expect(page.getByTestId("pianoroll-note")).toHaveCount(count);
    await expect(page.locator('[data-testid="pianoroll-note"][data-selected="true"]')).toHaveCount(1);
  }
  await expectSpans(agent, clipId, [
    [60, 1, 0.9],
    [60, 2, 0.9],
    [60, 3, 0.9],
  ]);
});

test("T-173 AC2 quick Ctrl+D presses all count, each as its own undo step", async ({ page, agent }) => {
  const messages = await holdableMessages(page);
  const { clipId } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 0.5, velocity: 30 },
    { pitch: 64, start: 0.5, length: 0.5, muted: true },
  ]);
  const at = (beat: number): Content[] => [
    { pitch: 60, start: beat, length: 0.5, velocity: 30, muted: false },
    { pitch: 64, start: beat + 0.5, length: 0.5, velocity: 100, muted: true },
  ];
  const notes = page.getByTestId("pianoroll-note");
  await selectAll(page, 2);
  // Four presses before the first answer of the engine.
  await messages.hold();
  for (let count = 0; count < 4; count++) await page.keyboard.press("Control+d");
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(8);
  await messages.release();
  await expectContent(agent, clipId, ...[0, 1, 2, 3, 4].map(at));
  await expect(notes).toHaveCount(10);
  // The last copy is selected, so the next press continues after it.
  await expect(page.locator('[data-testid="pianoroll-note"][data-selected="true"]')).toHaveCount(2);
  await page.keyboard.press("Control+d");
  await expectContent(agent, clipId, ...[0, 1, 2, 3, 4, 5].map(at));
  await expect(notes).toHaveCount(12);
  // Without holding anything back.
  await expect(page.locator('[data-testid="pianoroll-note"][data-selected="true"]')).toHaveCount(2);
  await page.keyboard.press("Control+d");
  await page.keyboard.press("Control+d");
  await expectContent(agent, clipId, ...[0, 1, 2, 3, 4, 5, 6, 7].map(at));
  // The track, the clip, its notes and seven copies.
  expect(await undoSteps(agent)).toBe(10);
});

test("T-173 Ctrl+D after a click on another note duplicates that note, not the copies still on their way", async ({
  page,
  agent,
}) => {
  const messages = await holdableMessages(page);
  const { clipId } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 64, start: 0, length: 1 },
  ]);
  const g = await geometry(page);
  await click(page, g, 0.5, 60);
  await expect.poll(async () => (await selectedIds(page)).length).toBe(1);
  await messages.hold();
  await page.keyboard.press("Control+d");
  await click(page, g, 0.5, 64);
  await expect.poll(async () => (await selectedIds(page)).length).toBe(1);
  await page.keyboard.press("Control+d");
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(2);
  await messages.release();
  await expectSpans(agent, clipId, [
    [60, 0, 1],
    [64, 0, 1],
    [60, 1, 1],
    [64, 1, 1],
  ]);
});

test("T-173 AC2 Ctrl+drag copies the selected notes in one undo step and leaves the originals", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openRiff(page, agent);
  const g = await geometry(page);
  await selectAll(page, 3);
  await page.keyboard.down("Control");
  const from = pointAt(g, 2.6, 67);
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  const to = pointAt(g, 5.6, 69);
  await page.mouse.move(to.x, to.y, { steps: 5 });
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(3);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
  await expect(page.getByTestId("pianoroll-grid")).toHaveAttribute("data-gesture", "copy");
  await saveScreenshot(page, "T-173", "ctrl-drag");
  await expectContent(agent, clipId, riffAt(0));
  await page.mouse.up();
  await page.keyboard.up("Control");
  await expectContent(agent, clipId, riffAt(0), riffAt(3, 2));
  await expectNewSelected(page, agent, clipId, noteIds);
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(0);
  expect(await undoSteps(agent)).toBe(4);
});

test("T-173 AC2 what counts is Ctrl at the end of the drag, also when it changes without a mouse move", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 1, length: 1 }]);
  const g = await geometry(page);
  const area = page.getByTestId("pianoroll-grid");
  const drafts = page.getByTestId("pianoroll-draft");
  const dragTo = async (from: number, to: number): Promise<void> => {
    const start = pointAt(g, from, 60);
    await page.mouse.move(start.x, start.y);
    await page.mouse.down();
    await page.mouse.move(start.x + (to - from) * g.pixelsPerBeat, start.y, { steps: 4 });
  };
  // Pressed during the drag.
  await dragTo(1.5, 3.5);
  await expect(area).toHaveAttribute("data-gesture", "move");
  await expect(drafts).toHaveCount(0);
  await page.keyboard.down("Control");
  await expect(area).toHaveAttribute("data-gesture", "copy");
  await expect(drafts).toHaveCount(1);
  await expect(page.locator('[data-testid="pianoroll-note"][data-start="1"]')).toHaveCount(1);
  await page.mouse.up();
  await page.keyboard.up("Control");
  await expectSpans(agent, clipId, [
    [60, 1, 1],
    [60, 3, 1],
  ]);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
  await expect(page.locator('[data-testid="pianoroll-note"][data-start="1"]')).toHaveAttribute(
    "data-selected",
    "false",
  );

  // Released during the drag: a move.
  await page.keyboard.down("Control");
  await dragTo(1.5, 5.5);
  await expect(area).toHaveAttribute("data-gesture", "copy");
  await page.keyboard.up("Control");
  await expect(area).toHaveAttribute("data-gesture", "move");
  await expect(drafts).toHaveCount(0);
  await page.mouse.up();
  // Only the pressed note, not the copy that was selected.
  await expectSpans(agent, clipId, [
    [60, 3, 1],
    [60, 5, 1],
  ]);

  // Back at the start: nothing happens. A click with Ctrl only changes the selection.
  await expect(page.locator('[data-testid="pianoroll-note"][data-start="5"]')).toHaveCount(1);
  await page.keyboard.down("Control");
  await dragTo(5.5, 5.52);
  await page.mouse.up();
  await click(page, g, 3.5, 60);
  await page.keyboard.up("Control");
  await page.waitForTimeout(200);
  expect(await undoSteps(agent)).toBe(5);
});

test("T-173 AC2 paste goes to the last clicked place, or to the playhead if that was moved after the click", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 0.5 }], {
    start: 4,
  });
  const g = await geometry(page);
  const marker = page.getByTestId("pianoroll-paste-marker");
  await setPlayhead(page, agent, 6.1);
  await selectAll(page, 1);
  await page.keyboard.press("Control+c");
  const starts = async (): Promise<number[]> => (await spans(agent, clipId)).map(([, start]) => start);

  // Nothing clicked: the grid line nearest to the playhead.
  await expect(marker).toHaveCount(0);
  await page.keyboard.press("Control+v");
  await expect.poll(starts).toEqual([0, 2]);
  // The next one follows, although the playhead did not move.
  await expect(marker).toHaveAttribute("data-beat", "2.5");
  await page.keyboard.press("Control+v");
  await expect.poll(starts).toEqual([0, 2, 2.5]);

  // A click wins over the playhead.
  await clickPastePlace(page, g, 4 + 5.1, 5);
  await page.keyboard.press("Control+v");
  await expect.poll(starts).toEqual([0, 2, 2.5, 5]);

  // The playhead put somewhere else wins over the earlier click. A click on a note is no place to paste.
  await clickPastePlace(page, g, 4 + 6.1, 6);
  await setPlayhead(page, agent, 5);
  await expect(marker).toHaveCount(0);
  await click(page, g, 4 + 0.25, 60);
  await page.keyboard.press("Control+v");
  await expect.poll(starts).toEqual([0, 1, 2, 2.5, 5]);

  // The playhead outside the clip: the clip start. The same note is there, so nothing is added.
  await setPlayhead(page, agent, 0);
  await expect(marker).toHaveCount(0);
  await page.keyboard.press("Control+v");
  await expect(page.getByTestId("pianoroll-notice")).toHaveText(
    "Nothing added: the same notes are already there",
  );
  expect(await starts()).toEqual([0, 1, 2, 2.5, 5]);
  // The track, the clip, its note and four pastes.
  expect(await undoSteps(agent)).toBe(7);
});

test("T-173 AC2 Ctrl+drag of an unselected note copies only that note, so the original can be copied twice", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 64, start: 0, length: 1 },
  ]);
  const g = await geometry(page);
  const drafts = page.getByTestId("pianoroll-draft");
  const [first = "", second = ""] = noteIds;
  // Something else is selected at the first drag, the first copy at the second one.
  await pianoNote(page, second).click();
  await expect.poll(() => selectedIds(page)).toEqual([second]);
  await page.keyboard.down("Control");
  for (const [index, beat] of [2, 3].entries()) {
    const from = pointAt(g, 0.5, 60);
    const to = pointAt(g, beat + 0.5, 60);
    await page.mouse.move(from.x, from.y);
    await page.mouse.down();
    await page.mouse.move(to.x, to.y, { steps: 5 });
    await expect(drafts).toHaveCount(1);
    await expect.poll(() => selectedIds(page)).toEqual([first]);
    await page.mouse.up();
    await expect(page.getByTestId("pianoroll-note")).toHaveCount(3 + index);
    await expect(drafts).toHaveCount(0);
    await expect(page.locator(`[data-start="${String(beat)}"][data-selected="true"]`)).toHaveCount(1);
  }
  await page.keyboard.up("Control");
  await expectSpans(agent, clipId, [
    [60, 0, 1],
    [64, 0, 1],
    [60, 2, 1],
    [60, 3, 1],
  ]);
  // The track, the clip, its notes and two copies.
  expect(await undoSteps(agent)).toBe(5);
});

test("T-173 Ctrl+click still toggles the selection, and Shift+drag still takes the selected notes along", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 64, start: 0, length: 1 },
  ]);
  const g = await geometry(page);
  const [first = "", second = ""] = noteIds;
  const expectSelected = (ids: string[]): Promise<void> =>
    expect.poll(async () => (await selectedIds(page)).sort()).toEqual([...ids].sort());
  await pianoNote(page, second).click();
  await expectSelected([second]);
  await pianoNote(page, first).click({ modifiers: ["Control"] });
  await expectSelected([first, second]);
  await pianoNote(page, first).click({ modifiers: ["Control"] });
  await expectSelected([second]);

  await page.keyboard.down("Shift");
  const from = pointAt(g, 0.5, 60);
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(from.x + 2 * g.pixelsPerBeat, from.y, { steps: 5 });
  await page.mouse.up();
  await page.keyboard.up("Shift");
  await expectSpans(agent, clipId, [
    [60, 2, 1],
    [64, 2, 1],
  ]);
});

test("T-173 a playhead set during playback wins over the earlier click, a moving one does not", async ({
  page,
  agent,
}) => {
  await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 0.5 }], { length: 64 });
  const g = await geometry(page);
  const marker = page.getByTestId("pianoroll-paste-marker");
  const playhead = page.getByTestId("playhead").first();
  const position = async (): Promise<number> => Number(await playhead.getAttribute("data-position"));
  await clickPastePlace(page, g, 5.1, 5);
  await agent.call("transport.play", {});
  await expect.poll(position).toBeGreaterThan(0.5);
  await expect(marker).toHaveAttribute("data-beat", "5");
  // Pausing leaves the playhead where playing took it.
  await agent.call("transport.pause", {});
  await expect(playhead).toHaveAttribute("data-playing", "false");
  await page.waitForTimeout(100);
  await expect(marker).toHaveAttribute("data-beat", "5");

  await agent.call("transport.play", {});
  await expect(playhead).toHaveAttribute("data-playing", "true");
  await agent.call("transport.setPosition", { position: 40 });
  await expect(marker).toHaveCount(0);
  await expect.poll(position).toBeGreaterThanOrEqual(40);

  // A click after that wins again, also when stopping takes the playhead back.
  await clickPastePlace(page, g, 3.1, 3);
  await agent.call("transport.stop", {});
  await expect(playhead).toHaveAttribute("data-playing", "false");
  await expect.poll(position).toBeLessThan(40);
  await expect(marker).toHaveAttribute("data-beat", "3");
  // Stop while stopped puts the playhead at the song start.
  expect(await position()).toBeGreaterThan(0);
  await agent.call("transport.stop", {});
  await expect(marker).toHaveCount(0);
});

test("T-173 a paste after seeking during playback goes to the playhead", async ({ page, agent }) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 0.5 }], {
    length: 64,
  });
  const g = await geometry(page);
  await selectAll(page, 1);
  await page.keyboard.press("Control+c");
  await clickPastePlace(page, g, 5.1, 5);
  await agent.call("transport.play", {});
  await agent.call("transport.setPosition", { position: 40 });
  await expect(page.getByTestId("pianoroll-paste-marker")).toHaveCount(0);
  await expect
    .poll(async () => Number(await page.getByTestId("playhead").first().getAttribute("data-position")))
    .toBeGreaterThanOrEqual(40);
  await page.keyboard.press("Control+v");
  await expect.poll(async () => (await spans(agent, clipId)).length).toBe(2);
  await agent.call("transport.stop", {});
  expect((await spans(agent, clipId))[1]?.[1]).toBeGreaterThanOrEqual(40);
});

test("T-173 playing and stopping keeps the clicked place", async ({ page, agent }) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 0.5 }]);
  const g = await geometry(page);
  await selectAll(page, 1);
  await page.keyboard.press("Control+c");
  await clickPastePlace(page, g, 5.1, 5);
  const playhead = page.getByTestId("playhead").first();
  await agent.call("transport.play", {});
  await expect(playhead).toHaveAttribute("data-playing", "true");
  await agent.call("transport.stop", {});
  await expect(playhead).toHaveAttribute("data-playing", "false");
  await expect(page.getByTestId("pianoroll-paste-marker")).toHaveAttribute("data-beat", "5");
  await page.keyboard.press("Control+v");
  await expectSpans(agent, clipId, [
    [60, 0, 0.5],
    [60, 5, 0.5],
  ]);
});

test("T-173 quick pastes follow each other, and after an undo the paste goes to the same place again", async ({
  page,
  agent,
}) => {
  const messages = await holdableMessages(page);
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 1 }]);
  const g = await geometry(page);
  const marker = page.getByTestId("pianoroll-paste-marker");
  await selectAll(page, 1);
  await page.keyboard.press("Control+c");
  await clickPastePlace(page, g, 2.1, 2);
  // Three pastes before the first answer of the engine.
  await messages.hold();
  for (let count = 0; count < 3; count++) await page.keyboard.press("Control+v");
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(3);
  await messages.release();
  await expectSpans(agent, clipId, [
    [60, 0, 1],
    [60, 2, 1],
    [60, 3, 1],
    [60, 4, 1],
  ]);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(4);
  await expect(marker).toHaveAttribute("data-beat", "5");

  for (const [beat, count] of [
    [4, 3],
    [3, 2],
  ] as const) {
    await page.keyboard.press("Control+z");
    await expect(page.getByTestId("pianoroll-note")).toHaveCount(count);
    await expect(marker).toHaveAttribute("data-beat", String(beat));
  }
  await page.keyboard.press("Control+v");
  await expectSpans(agent, clipId, [
    [60, 0, 1],
    [60, 2, 1],
    [60, 3, 1],
  ]);
});

test("T-173 notes that would start after the clip end are left out, and the user is told", async ({
  page,
  agent,
}) => {
  const { clipId } = await openRiff(page, agent, 4);
  const g = await geometry(page);
  const notice = page.getByTestId("pianoroll-notice");
  await selectAll(page, 3);
  await page.keyboard.press("Control+c");
  await clickPastePlace(page, g, 3.1, 3);
  await page.keyboard.press("Control+v");
  await expect(notice).toHaveText("1 of 3 notes left out: after the clip end");
  await expectContent(agent, clipId, riffAt(0), riffAt(2).slice(0, 2));
  await saveScreenshot(page, "T-173", "left-out");

  // Nothing fits: no command. The message goes away with the next action.
  await selectAll(page, 5);
  await expect(notice).toHaveText("");
  await page.keyboard.press("Control+d");
  await expect(notice).toHaveText("Nothing added: no room before the clip end");
  await click(page, g, 0.5, 62);
  await expect(notice).toHaveText("");
  // The track, the clip, its notes and the paste. The clip did not grow.
  expect(await undoSteps(agent)).toBe(4);
  const { tracks } = await agent.call("project.get", {});
  expect(tracks[0]?.clips.map(({ length }) => length)).toEqual([4]);
});

test("T-173 a looped clip takes notes up to its loop end", async ({ page, agent }) => {
  const { clipId } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 0.5 },
    { pitch: 62, start: 1, length: 0.5 },
  ]);
  await agent.call("clip.setLoop", { clipId, enabled: true, loopStart: 0, loopLength: 3 });
  const g = await geometry(page);
  await selectAll(page, 2);
  await page.keyboard.press("Control+c");
  await clickPastePlace(page, g, 2.1, 2);
  await page.keyboard.press("Control+v");
  await expect(page.getByTestId("pianoroll-notice")).toHaveText("1 of 2 notes left out: after the loop end");
  await expectSpans(agent, clipId, [
    [60, 0, 0.5],
    [62, 1, 0.5],
    [60, 2, 0.5],
  ]);
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-173 in a looped clip copies and moves stop before the loop end, so the engine takes every drop", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 0.5 },
    { pitch: 64, start: 5, length: 0.5 },
  ]);
  await agent.call("clip.setLoop", { clipId, enabled: true, loopStart: 0, loopLength: 3 });
  const g = await geometry(page);
  const from = pointAt(g, 0.25, 60);
  const to = pointAt(g, 5.25, 60);
  await page.keyboard.down("Control");
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 5 });
  await expect(page.getByTestId("pianoroll-draft")).toHaveAttribute("data-start", "2.75");
  await page.mouse.up();
  await page.keyboard.up("Control");
  await expectSpans(agent, clipId, [
    [60, 0, 0.5],
    [60, 2.75, 0.5],
    [64, 5, 0.5],
  ]);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
  await agent.call("edit.undo", {});
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);

  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 5 });
  await expect(page.locator('[data-testid="pianoroll-note"][data-start="2.75"]')).toHaveCount(1);
  await page.mouse.up();
  await expectSpans(agent, clipId, [
    [60, 2.75, 0.5],
    [64, 5, 0.5],
  ]);
  await page.keyboard.press("ArrowRight");
  // A note after the loop end can still get another pitch; it keeps its place.
  await click(page, g, 5.25, 64);
  await page.keyboard.press("ArrowUp");
  await expectSpans(agent, clipId, [
    [60, 2.75, 0.5],
    [65, 5, 0.5],
  ]);
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

for (const kind of ["looped", "shortened"] as const) {
  test(`T-173 notes after the end of a ${kind} clip never move against the arrow key or the drag`, async ({
    page,
    agent,
  }) => {
    const { clipId } = await openClipWithNotes(page, agent, [
      { pitch: 60, start: 2.5, length: 0.5 },
      { pitch: 64, start: 5, length: 0.5 },
    ]);
    if (kind === "looped") {
      await agent.call("clip.setLoop", { clipId, enabled: true, loopStart: 0, loopLength: 3 });
    }
    // The new length shows that the page knows the loop too.
    const length = kind === "looped" ? 9 : 3;
    await agent.call("clip.resize", { clipId, length });
    await expect(arrangementClip(page, clipId)).toHaveAttribute("data-length", String(length));
    // Counting the undo steps removes the clip and brings it back, so the piano roll can open it again. A looped clip
    // then shows only its loop; the note after the loop end is shown on request (T-220).
    let playhead = 0;
    const showBothNotes = async (): Promise<void> => {
      // Messages arrive in order: with this position the page knows the clip that came back.
      playhead += 1;
      await setPlayhead(page, agent, playhead);
      const outside = page.getByTestId("pianoroll-outside-notes");
      if (kind === "looped") {
        await expect(outside).toHaveText("1 note outside the loop");
        if ((await outside.getAttribute("aria-pressed")) !== "true") await outside.click();
        await expect(outside).toHaveAttribute("aria-pressed", "true");
      }
      await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
    };
    const before = await undoSteps(agent);
    await showBothNotes();
    const g = await geometry(page);
    const from = pointAt(g, 2.75, 60);
    const right = pointAt(g, 3.75, 60);
    const unchanged = async (): Promise<void> => {
      await page.waitForTimeout(150);
      await expectSpans(agent, clipId, [
        [60, 2.5, 0.5],
        [64, 5, 0.5],
      ]);
    };
    await selectAll(page, 2);
    await page.keyboard.press("ArrowRight");
    await unchanged();
    for (const modifier of [null, "Alt", "Control"]) {
      if (modifier !== null) await page.keyboard.down(modifier);
      await drag(page, from, right);
      if (modifier !== null) await page.keyboard.up(modifier);
      await unchanged();
    }
    expect(await undoSteps(agent)).toBe(before);
    await showBothNotes();
    // To the left they come back inside.
    await selectAll(page, 2);
    await page.keyboard.press("ArrowLeft");
    await expectSpans(agent, clipId, [
      [60, 0.25, 0.5],
      [64, 2.75, 0.5],
    ]);
    await expect(page.locator(".statusbar-error")).toHaveCount(0);
  });
}

test("T-173 a note off the grid after the loop end keeps its place when it is dragged up", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 5.1, length: 0.5 }]);
  await agent.call("clip.setLoop", { clipId, enabled: true, loopStart: 0, loopLength: 3 });
  await agent.call("clip.resize", { clipId, length: 9 });
  await expect(arrangementClip(page, clipId)).toHaveAttribute("data-length", "9");
  const g = await geometry(page);
  // The nearest grid line is to the left of the note.
  await drag(page, pointAt(g, 5.35, 60), pointAt(g, 5.35, 62));
  await expectSpans(agent, clipId, [[62, 5.1, 0.5]]);
});

test("T-173 the engine's answer selects the new notes only if nothing else was selected meanwhile", async ({
  page,
  agent,
}) => {
  const messages = await holdableMessages(page);
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 64, start: 0, length: 1 },
  ]);
  const g = await geometry(page);
  const other = noteIds[1] ?? "";
  await click(page, g, 0.5, 60);
  await expect.poll(async () => (await selectedIds(page)).length).toBe(1);
  await messages.hold();
  await page.keyboard.press("Control+d");
  await click(page, g, 0.5, 64);
  await expect.poll(() => selectedIds(page)).toEqual([other]);
  await expect.poll(() => messages.held()).toContain("answer to notes.add");
  await messages.release();
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(0);
  expect(await selectedIds(page)).toEqual([other]);
  await page.keyboard.press("Delete");
  await expectSpans(agent, clipId, [
    [60, 0, 1],
    [60, 1, 1],
  ]);
});

test("T-173 Ctrl+C, X, V and D in a text field and in the arrangement are not the piano roll's", async ({
  page,
  agent,
  context,
}) => {
  await context.grantPermissions(["clipboard-read", "clipboard-write"]);
  const { clipId } = await openRiff(page, agent);
  await page.evaluate(() => navigator.clipboard.writeText("before"));
  await selectAll(page, 3);
  await page.keyboard.press("Control+c");
  // The notes are not on the system clipboard, and copying them left it alone.
  expect(await page.evaluate(() => navigator.clipboard.readText())).toBe("before");

  // A text field anywhere on the page, also inside the piano roll.
  await page.evaluate(() => {
    const field = document.createElement("input");
    field.id = "probe";
    field.value = "text";
    document.querySelector("[data-testid=pianoroll-scroll]")?.append(field);
  });
  const field = page.locator("#probe");
  await field.focus();
  await field.selectText();
  await page.keyboard.press("Control+c");
  expect(await page.evaluate(() => navigator.clipboard.readText())).toBe("text");
  await page.keyboard.press("Control+x");
  await expect(field).toHaveValue("");
  await page.keyboard.press("Control+v");
  await page.keyboard.press("Control+v");
  await expect(field).toHaveValue("texttext");
  await field.evaluate((element) => element.remove());

  // With the clip selected in the arrangement only the piano roll's notes are duplicated, and the other way round.
  await arrangementClip(page, clipId).click();
  await expect(arrangementClip(page, clipId)).toHaveAttribute("data-selected", "true");
  for (const key of ["c", "x", "v"]) await page.keyboard.press(`Control+${key}`);
  await page.waitForTimeout(200);
  await expectContent(agent, clipId, riffAt(0));
  expect(await undoSteps(agent)).toBe(3);
});
