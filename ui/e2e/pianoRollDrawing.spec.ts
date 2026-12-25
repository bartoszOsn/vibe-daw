// T-172: adding, deleting and resizing notes quickly. Results are read from the engine (notes.list), and the
// number of undo steps by undoing (edit.undo).
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import type { NoteInput } from "@vibe-daw/schema";
import { engineUrl, expect, test } from "./fixtures";
import {
  type Geometry,
  type Span,
  arrangementClip,
  boxOf,
  drag,
  expectSpans,
  geometry,
  holdableMessages,
  listNotes,
  openClipWithNotes,
  pianoNote,
  pointAt,
  selectedIds,
  shape,
  spans,
  undoSteps,
} from "./pianoRollHelpers";

const screenshotDir = resolve(dirname(fileURLToPath(import.meta.url)), "..", "test-results");

interface Point {
  x: number;
  y: number;
}

async function screenshot(page: Page, name: string): Promise<void> {
  mkdirSync(screenshotDir, { recursive: true });
  await page.getByTestId("pianoroll").screenshot({ path: resolve(screenshotDir, `T-172-${name}.png`) });
}

async function drawMode(page: Page): Promise<void> {
  await page.getByTestId("pianoroll-draw").click();
  await expect(page.getByTestId("pianoroll-draw")).toHaveAttribute("aria-pressed", "true");
}

const click = (page: Page, at: Point): Promise<void> => page.mouse.click(at.x, at.y);
const doubleClick = (page: Page, at: Point): Promise<void> => page.mouse.dblclick(at.x, at.y);

/** Middle of a note's left or right edge grip. */
async function grip(page: Page, noteId: string | undefined, side: "start" | "end"): Promise<Point> {
  const box = await boxOf(
    pianoNote(page, noteId ?? "").getByTestId(
      side === "start" ? "pianoroll-note-start" : "pianoroll-note-edge",
    ),
  );
  return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
}

const shifted = (g: Geometry, from: Point, beats: number): Point => ({
  x: from.x + beats * g.pixelsPerBeat,
  y: from.y,
});

const THREE: NoteInput[] = [
  { pitch: 60, start: 1, length: 1 },
  { pitch: 64, start: 3, length: 1 },
  { pitch: 67, start: 5, length: 1 },
];

test("T-172 AC1 a double click on empty space adds one note, without draw mode and in one undo step", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, THREE, { start: 4 });
  const before = shape(await listNotes(agent, clipId));
  const g = await geometry(page);
  expect(g.snapStep).toBe(0.25);
  await doubleClick(page, pointAt(g, 4 + 2.3, 62));
  await expect.poll(async () => (await listNotes(agent, clipId)).length).toBe(4);
  const added = (await listNotes(agent, clipId)).find((note) => !noteIds.includes(note.id));
  expect(added).toMatchObject({ pitch: 62, start: 2.25, length: 0.25, velocity: 100 });
  await expect.poll(() => selectedIds(page)).toEqual([added?.id]);
  await expect(page.getByTestId("pianoroll-draw")).toHaveAttribute("aria-pressed", "false");
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(0);

  await agent.call("edit.undo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(before);
  // The track, the clip and its notes.
  expect(await undoSteps(agent)).toBe(3);
});

test("T-172 AC1 a double click on a note deletes only that note and keeps the selection of the others", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, THREE);
  const before = shape(await listNotes(agent, clipId));
  const g = await geometry(page);
  await click(page, pointAt(g, 1.5, 60));
  await page.keyboard.down("Shift");
  await click(page, pointAt(g, 3.5, 64));
  await page.keyboard.up("Shift");
  await expect.poll(() => selectedIds(page)).toEqual([noteIds[0], noteIds[1]]);

  // Not selected: the first click alone would have selected only this note. The mouse shakes a little.
  const at = pointAt(g, 5.5, 67);
  await page.mouse.move(at.x, at.y);
  await page.mouse.down();
  await page.mouse.move(at.x + 1, at.y + 1);
  await page.mouse.up();
  await page.mouse.move(at.x + 2, at.y);
  await page.mouse.down();
  await page.mouse.move(at.x + 1, at.y);
  await page.mouse.up();
  await expect.poll(async () => shape(await listNotes(agent, clipId))).toEqual(before.slice(0, 2));
  await expect.poll(() => selectedIds(page)).toEqual([noteIds[0], noteIds[1]]);
  await agent.call("edit.undo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(before);

  // One of the selected notes, pressed on its edge.
  const edge = await grip(page, noteIds[0], "end");
  await doubleClick(page, edge);
  await expect.poll(async () => shape(await listNotes(agent, clipId))).toEqual(before.slice(1));
  await expect.poll(() => selectedIds(page)).toEqual([noteIds[1]]);
  await agent.call("edit.undo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(before);
  // The track, the clip and its notes.
  expect(await undoSteps(agent)).toBe(3);
});

test("T-172 AC1 what is not a double click neither adds nor deletes", async ({ page, agent }) => {
  const { clipId } = await openClipWithNotes(page, agent, THREE);
  const before = await spans(agent, clipId);
  const g = await geometry(page);
  const onNote = pointAt(g, 1.5, 60);
  const empty = pointAt(g, 2.5, 62);
  // Two slow clicks; one click on the note and one beside it; clicks with Shift.
  for (const at of [onNote, empty]) {
    await click(page, at);
    await page.waitForTimeout(550);
    await click(page, at);
    await page.waitForTimeout(550);
  }
  await click(page, onNote);
  await click(page, pointAt(g, 1.5, 61));
  await page.keyboard.down("Shift");
  await doubleClick(page, onNote);
  await doubleClick(page, empty);
  await page.keyboard.up("Shift");
  // A quick click and then a selection rectangle from the same place.
  await click(page, empty);
  await drag(page, empty, pointAt(g, 4, 65));
  await page.waitForTimeout(200);
  expect(await spans(agent, clipId)).toEqual(before);

  // A quick click and then a drag of the note moves it.
  await click(page, onNote);
  await drag(page, onNote, shifted(g, onNote, 1));
  await expectSpans(agent, clipId, [
    [60, 2, 1],
    [64, 3, 1],
    [67, 5, 1],
  ]);
  // The track, the clip, its notes and the move. Counted at the end: while the steps are undone and done again
  // the clip is gone from the page for a moment, and the mouse would miss the note.
  expect(await undoSteps(agent)).toBe(4);
});

test("T-172 AC1 a third click does not delete the note that a double click added", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, []);
  const g = await geometry(page);
  const at = pointAt(g, 2.1, 62);
  await doubleClick(page, at);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
  await click(page, at);
  await page.waitForTimeout(200);
  await expectSpans(agent, clipId, [[62, 2, 0.25]]);

  await drawMode(page);
  const other = pointAt(g, 4.1, 62);
  await click(page, other);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
  await click(page, other);
  await click(page, other);
  await page.waitForTimeout(200);
  await expectSpans(agent, clipId, [
    [62, 2, 0.25],
    [62, 4, 0.25],
  ]);
});

for (const engine of ["fast", "slow"] as const) {
  test(`T-172 many quick clicks add one note, also a very short one, with a ${engine} engine`, async ({
    page,
    agent,
  }) => {
    const messages = await holdableMessages(page);
    const { clipId } = await openClipWithNotes(page, agent, []);
    const g = await geometry(page);
    /** Clicks quickly; the slow engine answers only after all clicks. */
    const clicks = async (at: Point, count: number): Promise<void> => {
      if (engine === "slow") await messages.hold();
      for (let index = 0; index < count; index++) {
        await click(page, at);
        await page.waitForTimeout(30);
      }
      await messages.release();
      await page.waitForTimeout(200);
    };
    const expected: Span[] = [];
    const expectAdded = async (span: Span): Promise<void> => {
      expected.push(span);
      await expectSpans(agent, clipId, expected);
      await expect(page.getByTestId("pianoroll-note")).toHaveCount(expected.length);
      await expect(page.getByTestId("pianoroll-draft")).toHaveCount(0);
    };
    await clicks(pointAt(g, 1.1, 62), 6);
    await expectAdded([62, 1, 0.25]);
    await drawMode(page);
    await clicks(pointAt(g, 2.1, 62), 5);
    await expectAdded([62, 2, 0.25]);

    // With Alt a note of 1/32 beat, the last used length from now on. The clicks lie beside the new notes.
    await page.keyboard.down("Alt");
    const from = pointAt(g, 3, 62);
    await page.mouse.move(from.x, from.y);
    await page.mouse.down();
    await page.mouse.move(from.x + 5, from.y);
    await page.mouse.move(from.x, from.y);
    await page.mouse.up();
    await page.keyboard.up("Alt");
    await expect(page.getByTestId("pianoroll-note")).toHaveCount(3);
    const drawn = (await spans(agent, clipId))[2];
    if (drawn === undefined) throw new Error("no note was drawn");
    expect(drawn[2]).toBeLessThan(0.1);
    expected.push(drawn);
    await clicks(pointAt(g, 4.2, 62), 5);
    await expectAdded([62, 4, drawn[2]]);
    await page.getByTestId("pianoroll-draw").click();
    await clicks(pointAt(g, 5.2, 62), 6);
    await expectAdded([62, 5, drawn[2]]);
  });
}

// 30 ms between the clicks: with a fast engine the added note is there before the next click, or the deleted one gone.
for (const engine of ["fast", "slow"] as const) {
  for (const mode of ["select", "draw"] as const) {
    test(`T-173 further quick clicks after a double click do nothing: ${mode} mode, ${engine} engine`, async ({
      page,
      agent,
    }) => {
      const messages = await holdableMessages(page);
      const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 6, length: 1 }]);
      const g = await geometry(page);
      if (mode === "draw") await drawMode(page);
      const clicks = async (at: Point, count: number): Promise<void> => {
        if (engine === "slow") await messages.hold();
        for (let index = 0; index < count; index++) {
          await click(page, at);
          await page.waitForTimeout(30);
        }
        await messages.release();
        await page.waitForTimeout(200);
      };
      // The track, the clip and its note.
      let steps = 3;
      const expected: Span[] = [[60, 6, 1]];
      for (const [index, count] of [2, 3, 4, 5, 6].entries()) {
        await clicks(pointAt(g, index + 0.1, 62), count);
        expected.splice(index, 0, [62, index, 0.25]);
        await expectSpans(agent, clipId, expected);
        await expect(page.getByTestId("pianoroll-note")).toHaveCount(expected.length);
        steps += 1;
      }
      // Deleting: the clicks after the second one hit the empty space where the note was.
      for (const [index, count] of [4, 5, 3, 6].entries()) {
        await clicks(pointAt(g, index + 0.1, 62), count);
        expected.shift();
        await expectSpans(agent, clipId, expected);
        await expect(page.getByTestId("pianoroll-note")).toHaveCount(expected.length);
        steps += 1;
      }
      expect(await undoSteps(agent)).toBe(steps);
    });
  }
}

test("T-173 right after a double click a drag still moves the new note, and a later double click deletes it", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, []);
  const g = await geometry(page);
  const at = pointAt(g, 2.1, 62);
  await doubleClick(page, at);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
  await drag(page, at, shifted(g, at, 1));
  await expectSpans(agent, clipId, [[62, 3, 0.25]]);
  await expect(page.locator('[data-testid="pianoroll-note"][data-start="3"]')).toBeVisible();
  await doubleClick(page, shifted(g, at, 1));
  await expectSpans(agent, clipId, []);
});

test("T-172 a click on a note that the engine has not answered yet does nothing", async ({ page, agent }) => {
  const messages = await holdableMessages(page);
  const { clipId } = await openClipWithNotes(page, agent, []);
  const g = await geometry(page);
  await drawMode(page);
  await messages.hold();
  await drag(page, pointAt(g, 1.1, 62), pointAt(g, 2.9, 62));
  await expectSpans(agent, clipId, [[62, 1, 2]]);
  await click(page, pointAt(g, 2.1, 62));
  await messages.release();
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
  await page.waitForTimeout(200);
  await expectSpans(agent, clipId, [[62, 1, 2]]);
  // The track, the clip and the note.
  expect(await undoSteps(agent)).toBe(3);
});

test("T-172 AC1 in draw mode a double click also adds one note, or deletes; also with a slow engine", async ({
  page,
  agent,
}) => {
  // Everything from the engine arrives 200 ms late, in the same order.
  await page.routeWebSocket(engineUrl(), (socket) => {
    const server = socket.connectToServer();
    server.onMessage((message) => {
      setTimeout(() => socket.send(message), 200);
    });
  });
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 1, length: 1 }]);
  await drawMode(page);
  const g = await geometry(page);
  await doubleClick(page, pointAt(g, 3.1, 62));
  // Shown before the engine has answered, and without a gap when it does.
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(1);
  const shown = await page.evaluate(async () => {
    const counts = new Set<number>();
    const area = document.querySelector("[data-testid=pianoroll-grid]");
    const until = performance.now() + 800;
    while (performance.now() < until) {
      counts.add(area?.querySelectorAll(".pianoroll-note").length ?? 0);
      await new Promise(requestAnimationFrame);
    }
    return [...counts];
  });
  expect(shown).toEqual([2]);
  await expect(page.getByTestId("pianoroll-draft")).toHaveCount(0);
  await expectSpans(agent, clipId, [
    [60, 1, 1],
    [62, 3, 0.25],
  ]);
  await doubleClick(page, pointAt(g, 1.5, 60));
  await expectSpans(agent, clipId, [[62, 3, 0.25]]);
});

test("T-172 AC2 drawing with a drag sets the length, and the next clicked notes have it, also in another clip", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, []);
  const { tracks } = await agent.call("project.get", {});
  const { clip: other } = await agent.call("clip.createMidi", {
    trackId: tracks[0]?.id ?? "",
    start: 8,
    length: 8,
  });
  await drawMode(page);
  const g = await geometry(page);

  // To the right; the row stays the pressed one.
  const from = pointAt(g, 1.1, 62);
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await expect(page.getByTestId("pianoroll-draft")).toHaveAttribute("data-length", "0.25");
  await page.mouse.move(pointAt(g, 2.45, 65).x, pointAt(g, 2.45, 65).y, { steps: 5 });
  await expect(page.getByTestId("pianoroll-draft")).toHaveAttribute("data-length", "1.5");
  await screenshot(page, "drawing");
  expect(await spans(agent, clipId)).toEqual([]);
  await page.mouse.up();
  await expectSpans(agent, clipId, [[62, 1, 1.5]]);

  // The next click, and one undo step for each.
  await click(page, pointAt(g, 4.1, 64));
  await expectSpans(agent, clipId, [
    [62, 1, 1.5],
    [64, 4, 1.5],
  ]);
  await agent.call("edit.undo", {});
  await expectSpans(agent, clipId, [[62, 1, 1.5]]);
  await agent.call("edit.undo", {});
  await expectSpans(agent, clipId, []);

  // To the left: the pressed cell stays the end. Not before the clip start.
  await drag(page, pointAt(g, 3.1, 62), pointAt(g, 2.02, 62));
  await expectSpans(agent, clipId, [[62, 2, 1.25]]);
  await drag(page, pointAt(g, 0.6, 64), { x: g.grid.x - 40, y: pointAt(g, 0, 64).y });
  await expectSpans(agent, clipId, [
    [64, 0, 0.75],
    [62, 2, 1.25],
  ]);
  // Back to the press: the shortest length is one grid step.
  const back = pointAt(g, 6.1, 62);
  await page.mouse.move(back.x, back.y);
  await page.mouse.down();
  await page.mouse.move(back.x + 100, back.y, { steps: 3 });
  await page.mouse.move(back.x, back.y, { steps: 3 });
  await page.mouse.up();
  await expectSpans(agent, clipId, [
    [64, 0, 0.75],
    [62, 2, 1.25],
    [62, 6, 0.25],
  ]);

  // A resized note sets the length too, and a double click without draw mode uses it.
  await page.getByTestId("pianoroll-draw").click();
  const last = (await listNotes(agent, clipId)).at(-1);
  await expect(pianoNote(page, last?.id ?? "")).toBeVisible();
  const edge = await grip(page, last?.id, "end");
  await drag(page, edge, shifted(g, edge, 0.75));
  await expectSpans(agent, clipId, [
    [64, 0, 0.75],
    [62, 2, 1.25],
    [62, 6, 1],
  ]);
  await arrangementClip(page, other.id).dblclick();
  await expect(page.getByTestId("pianoroll")).toHaveAttribute("data-clip-id", other.id);
  await expect(page.getByTestId("pianoroll-scroll")).toHaveAttribute("data-opened", "true");
  await doubleClick(page, pointAt(await geometry(page), 8 + 2.1, 62));
  await expectSpans(agent, other.id, [[62, 2, 1]]);
});

test("T-172 AC3 the left edge resizes and keeps the end, also of several notes", async ({ page, agent }) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 60, start: 2, length: 2 },
    { pitch: 64, start: 0.5, length: 1 },
    { pitch: 67, start: 5, length: 1 },
  ]);
  const before = shape(await listNotes(agent, clipId));
  const g = await geometry(page);
  let from = await grip(page, noteIds[0], "start");
  await drag(page, from, shifted(g, from, 0.8));
  await expectSpans(agent, clipId, [
    [64, 0.5, 1],
    [60, 2.75, 1.25],
    [67, 5, 1],
  ]);
  await agent.call("edit.undo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(before);
  await expect(pianoNote(page, noteIds[0] ?? "")).toHaveAttribute("data-start", "2");

  // Not past the end: one grid step stays.
  await drag(page, from, shifted(g, from, 4));
  await expectSpans(agent, clipId, [
    [64, 0.5, 1],
    [60, 3.75, 0.25],
    [67, 5, 1],
  ]);
  await agent.call("edit.undo", {});
  await expect(pianoNote(page, noteIds[0] ?? "")).toHaveAttribute("data-start", "2");

  // Two selected notes; the second one stops at the clip start.
  await click(page, pointAt(g, 1, 64));
  await page.keyboard.down("Shift");
  await click(page, pointAt(g, 3, 60));
  await page.keyboard.up("Shift");
  from = await grip(page, noteIds[0], "start");
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(shifted(g, from, -1).x, from.y, { steps: 5 });
  await expect(pianoNote(page, noteIds[1] ?? "")).toHaveAttribute("data-start", "0");
  await screenshot(page, "left-edge");
  await page.mouse.up();
  await expectSpans(agent, clipId, [
    [64, 0, 1.5],
    [60, 1, 3],
    [67, 5, 1],
  ]);
  await agent.call("edit.undo", {});
  expect(shape(await listNotes(agent, clipId))).toEqual(before);
});

// The page gets the answer to an edit, the edit's project.changed and the one of an undo right after it. It may
// draw after each of them or only after several.
for (const undoneBy of ["an agent", "Ctrl+Z"] as const) {
  for (const { name, first } of [
    { name: "all messages at once", first: null },
    { name: "the answer first", first: "answer" },
    { name: "the answer and the edit first", first: "project.changed" },
  ]) {
    test(`T-172 an edit undone at once by ${undoneBy} does not stay on the screen: ${name}`, async ({
      page,
      agent,
    }) => {
      const messages = await holdableMessages(page);
      const { clipId, noteIds } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 2, length: 2 }]);
      const note = pianoNote(page, noteIds[0] ?? "");
      const g = await geometry(page);
      // No note sounds, so the page sends only the edits.
      await page.getByTestId("pianoroll-preview").click();
      const undo = async (): Promise<void> => {
        if (undoneBy === "Ctrl+Z") await page.keyboard.press("Control+z");
        else await agent.call("edit.undo", {});
      };
      const releaseInOrder = async (command: string): Promise<void> => {
        const answers = [`answer to ${command}`, "answer to edit.undo"];
        const relevant = [...answers, "project.changed"];
        await expect
          .poll(async () => (await messages.held()).filter((message) => relevant.includes(message)))
          .toEqual([
            answers[0],
            "project.changed",
            ...(undoneBy === "Ctrl+Z" ? [answers[1]] : []),
            "project.changed",
          ]);
        if (first !== null) {
          const last = first === "answer" ? `answer to ${command}` : first;
          await messages.release((await messages.held()).indexOf(last) + 1);
          // Time to draw and to ask for the notes; that answer is held as well.
          await page.waitForTimeout(100);
        }
        await messages.release();
      };

      await messages.hold();
      const from = await grip(page, noteIds[0], "start");
      await drag(page, from, shifted(g, from, 0.8));
      await expectSpans(agent, clipId, [[60, 2.75, 1.25]]);
      await expect(note).toHaveAttribute("data-start", "2.75");
      await undo();
      await expectSpans(agent, clipId, [[60, 2, 2]]);
      await releaseInOrder("notes.update");
      await expect(note).toHaveAttribute("data-start", "2");

      // An added note.
      await messages.hold();
      await doubleClick(page, pointAt(g, 5.1, 62));
      await expectSpans(agent, clipId, [
        [60, 2, 2],
        [62, 5, 1.25],
      ]);
      await expect(page.getByTestId("pianoroll-draft")).toHaveCount(1);
      await undo();
      await expectSpans(agent, clipId, [[60, 2, 2]]);
      await releaseInOrder("notes.add");
      await expect(page.getByTestId("pianoroll-draft")).toHaveCount(0);
      await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
    });
  }
}

test("T-172 AC3 the left edge of a note that crosses the clip end stays inside the clip", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 2, length: 4 }], {
    length: 4,
  });
  const g = await geometry(page);
  const from = await grip(page, noteIds[0], "start");
  await drag(page, from, shifted(g, from, 3));
  await expectSpans(agent, clipId, [[60, 4 - g.snapStep, 2 + g.snapStep]]);
  await expect(page.getByRole("alert")).toHaveCount(0);
});

test("T-172 AC3 Alt switches snapping off for drawing, double click, moving and resizing", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, []);
  const g = await geometry(page);
  const pixel = 1 / g.pixelsPerBeat;
  /** The only note, up to one pixel. */
  const expectNear = async (start: number, length: number): Promise<void> => {
    await expect
      .poll(
        async () => {
          const notes = await spans(agent, clipId);
          const [only] = notes;
          return (
            notes.length === 1 &&
            only !== undefined &&
            Math.abs(only[1] - start) <= 1.5 * pixel &&
            Math.abs(only[2] - length) <= 1.5 * pixel
          );
        },
        `a note at ${String(start)}, ${String(length)} long`,
      )
      .toBe(true);
  };
  const noteId = async (): Promise<string | undefined> => (await listNotes(agent, clipId))[0]?.id;
  await page.keyboard.down("Alt");
  await doubleClick(page, pointAt(g, 2.37, 62));
  await expectNear(2.37, g.snapStep);
  await agent.call("edit.undo", {});
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(0);

  await drawMode(page);
  await drag(page, pointAt(g, 1.37, 62), pointAt(g, 2.49, 62));
  await expectNear(1.37, 1.12);
  await expect(pianoNote(page, (await noteId()) ?? "")).toBeVisible();
  await screenshot(page, "alt-off-grid");

  await drag(page, pointAt(g, 2, 62), pointAt(g, 2.44, 62));
  await expectNear(1.81, 1.12);
  await expect(pianoNote(page, (await noteId()) ?? "")).not.toHaveAttribute("data-start", /^1\.3/);
  let edge = await grip(page, await noteId(), "start");
  await drag(page, edge, shifted(g, edge, -0.6));
  await expectNear(1.21, 1.72);
  await expect(pianoNote(page, (await noteId()) ?? "")).toHaveAttribute("data-start", /^1\.2/);
  edge = await grip(page, await noteId(), "end");
  await drag(page, edge, shifted(g, edge, 0.4));
  await expectNear(1.21, 2.12);
  await page.keyboard.up("Alt");
});

test("T-172 AC3 Alt pressed or released during a drag takes effect at once, and opens no menu", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 1, length: 1 }]);
  const g = await geometry(page);
  const note = pianoNote(page, noteIds[0] ?? "");
  await page.evaluate(() => {
    const seen: boolean[] = [];
    (window as unknown as { altPrevented: boolean[] }).altPrevented = seen;
    for (const type of ["keydown", "keyup"])
      window.addEventListener(type, (event) => {
        if ((event as KeyboardEvent).key === "Alt") seen.push(event.defaultPrevented);
      });
  });
  const from = pointAt(g, 1.5, 60);
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(shifted(g, from, 1.1).x, from.y, { steps: 4 });
  await expect(note).toHaveAttribute("data-start", "2");
  await page.keyboard.down("Alt");
  await expect(note).toHaveAttribute("data-start", /^2\.(09|1)/);
  await page.keyboard.up("Alt");
  await expect(note).toHaveAttribute("data-start", "2");
  await page.keyboard.down("Alt");
  await expect(note).toHaveAttribute("data-start", /^2\.(09|1)/);
  await page.mouse.up();
  await page.keyboard.up("Alt");
  await expect.poll(async () => (await listNotes(agent, clipId))[0]?.start).toBeCloseTo(2.1, 1);
  expect((await listNotes(agent, clipId))[0]?.start).not.toBe(2);
  expect(await page.evaluate(() => (window as unknown as { altPrevented: boolean[] }).altPrevented)).toEqual([
    true,
    true,
    true,
    true,
  ]);

  // While drawing: the pressed cell stays, the dragged end becomes free.
  await drawMode(page);
  await page.mouse.move(pointAt(g, 4.1, 62).x, pointAt(g, 4.1, 62).y);
  await page.mouse.down();
  await page.mouse.move(pointAt(g, 5.35, 62).x, from.y, { steps: 4 });
  const draft = page.getByTestId("pianoroll-draft");
  await expect(draft).toHaveAttribute("data-length", "1.25");
  await page.keyboard.down("Alt");
  await expect(draft).toHaveAttribute("data-length", /^1\.3/);
  await expect(draft).toHaveAttribute("data-start", "4");
  await page.keyboard.up("Alt");
  await expect(draft).toHaveAttribute("data-length", "1.25");
  await page.mouse.up();
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
});

test("T-172 very short notes keep three zones, and the cursor shows what a drag will do", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 72, start: 0, length: 1 }]);
  const g = await geometry(page);
  /** Beats of a width in px. */
  const px = (width: number): number => width / g.pixelsPerBeat;
  const { noteIds } = await agent.call("notes.add", {
    clipId,
    notes: [
      { pitch: 70, start: 1, length: px(1) },
      { pitch: 71, start: 1, length: px(4) },
      { pitch: 73, start: 1, length: px(8) },
      { pitch: 73, start: 1 + px(8), length: px(8) }, // directly after the one before
      { pitch: 74, start: 1, length: px(5) },
      { pitch: 74, start: 1 + px(5), length: px(5) }, // the zones outside do not cover a neighbour
      { pitch: 75, start: 1, length: px(40) },
    ],
  });
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(8);
  await screenshot(page, "short-notes");
  /** Zone widths in px, measured in quarter pixels along the middle of the note's row. */
  const zones = async (index: number): Promise<Record<string, number>> => {
    const id = noteIds[index] ?? "";
    const box = await boxOf(pianoNote(page, id));
    return page.evaluate(
      ({ id, box }) => {
        const found: Record<string, number> = { start: 0, body: 0, end: 0 };
        const order: string[] = [];
        for (let x = box.x - 10; x < box.x + box.width + 10; x += 0.25) {
          const hit = document.elementFromPoint(x, box.y + box.height / 2);
          if (hit?.closest<HTMLElement>("[data-note-id]")?.dataset["noteId"] !== id) continue;
          const zone = hit.closest<HTMLElement>("[data-note-zone]")?.dataset["noteZone"] ?? "body";
          const cursor = getComputedStyle(hit).cursor;
          if (cursor !== (zone === "body" ? "move" : "ew-resize")) throw new Error(`${zone}: ${cursor}`);
          found[zone] = (found[zone] ?? 0) + 0.25;
          if (order.at(-1) !== zone) order.push(zone);
        }
        if (order.join() !== "start,body,end") throw new Error(`zones ${order.join()}`);
        return found;
      },
      { id, box },
    );
  };
  for (let index = 0; index < noteIds.length; index++) {
    const { start = 0, body = 0, end = 0 } = await zones(index);
    test.info().annotations.push({
      type: `note ${String(index)}`,
      description: `${String(start)} / ${String(body)} / ${String(end)} px`,
    });
    console.log(
      `T-172 zones of note ${String(index)}: ${String(start)} / ${String(body)} / ${String(end)} px`,
    );
    // Two notes of 5 px side by side share the little room there is.
    const least = index === 4 || index === 5 ? 0.75 : 2;
    expect(Math.min(start, body, end)).toBeGreaterThanOrEqual(least);
  }

  const cursor = (): Promise<string> =>
    page.getByTestId("pianoroll-grid").evaluate((element) => getComputedStyle(element).cursor);
  expect(await cursor()).toBe("auto");
  await drawMode(page);
  expect(await cursor()).toBe("crosshair");
  // During a drag the cursor stays, also over other notes and rows.
  const edge = await grip(page, noteIds[6], "end");
  await page.mouse.move(edge.x, edge.y);
  await page.mouse.down();
  const to = pointAt(g, 0.5, 72);
  await page.mouse.move(to.x, to.y, { steps: 3 });
  expect(await cursor()).toBe("ew-resize");
  await page.mouse.up();
  expect(await cursor()).toBe("crosshair");
});
