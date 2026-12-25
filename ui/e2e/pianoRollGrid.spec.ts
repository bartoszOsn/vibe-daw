// T-173 AC1: the grid list of the piano roll. Lines are read from a screenshot, results from the engine (notes.list).
import type { Page } from "@playwright/test";
import { expect, openUi, test } from "./fixtures";
import {
  type Geometry,
  arrangementClip,
  drag,
  editor,
  expectSpans,
  geometry,
  openClipWithNotes,
  pianoNote,
  pointAt,
  saveScreenshot,
  spans,
  undoSteps,
} from "./pianoRollHelpers";

const THIRD = 1 / 3;

async function chooseGrid(page: Page, label: string): Promise<Geometry> {
  await page.getByTestId("pianoroll-grid-choice").selectOption({ label });
  return geometry(page);
}

/** Song beats of the vertical lines in the row of `pitch` (without notes) between two song beats, from a screenshot. */
async function drawnLines(
  page: Page,
  g: Geometry,
  pitch: number,
  from: number,
  to: number,
): Promise<number[]> {
  const left = Math.round(pointAt(g, from, pitch).x);
  const width = Math.round((to - from) * g.pixelsPerBeat);
  const y = Math.round(pointAt(g, from, pitch).y);
  // Away from the mouse, so that nothing is lit.
  await page.mouse.move(5, 5);
  const png = await page.screenshot({ clip: { x: left, y, width, height: 1 } });
  const columns = await page.evaluate(async (data) => {
    const image = new Image();
    image.src = `data:image/png;base64,${data}`;
    await image.decode();
    const canvas = document.createElement("canvas");
    canvas.width = image.width;
    canvas.height = 1;
    const context = canvas.getContext("2d");
    if (context === null) throw new Error("no canvas");
    context.drawImage(image, 0, 0);
    const { data: pixels } = context.getImageData(0, 0, image.width, 1);
    const values: number[] = [];
    for (let x = 0; x < image.width; x++) {
      values.push((pixels[4 * x] ?? 0) + (pixels[4 * x + 1] ?? 0) + (pixels[4 * x + 2] ?? 0));
    }
    const background = [...values].sort((a, b) => a - b)[Math.floor(values.length / 2)] ?? 0;
    return values.flatMap((value, x) =>
      Math.abs(value - background) > 3 && Math.abs((values[x - 1] ?? background) - background) <= 3
        ? [x]
        : [],
    );
  }, png.toString("base64"));
  return columns.map((x) => g.rangeStart + (left + x - g.grid.x) / g.pixelsPerBeat);
}

/** The drawn lines are exactly `expected`, up to 1.5 px. */
async function expectLines(
  page: Page,
  g: Geometry,
  pitch: number,
  range: [from: number, to: number],
  expected: number[],
): Promise<void> {
  const lines = await drawnLines(page, g, pitch, ...range);
  const wrong = lines.filter((line, index) => {
    const distance = Math.abs(line - (expected[index] ?? Infinity)) * g.pixelsPerBeat;
    return distance > 1.5;
  });
  expect({ count: lines.length, wrong, lines }).toEqual({ count: expected.length, wrong: [], lines });
}

/** A number equal up to the rounding of beats. */
const near = (beat: number): number => expect.closeTo(beat, 8) as unknown as number;

/** Multiples of `step` inside a range (its ends left out). */
const multiples = (step: number, from: number, to: number): number[] =>
  Array.from({ length: Math.round(to / step) + 1 }, (_, index) => index * step).filter(
    (beat) => beat > from + 1e-6 && beat < to - 1e-6,
  );

test("T-173 AC1 with 1/8 triplet, drawn notes start at multiples of 1/3 beat and the grid lines match", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [], { start: 4 });
  const g = await chooseGrid(page, "1/8 triplet");
  expect(g.snapStep).toBeCloseTo(THIRD, 12);
  await page.getByTestId("pianoroll-draw").click();
  const cells = [0, 1, 2, 4, 5, 10, 13, 17, 23];
  for (const [index, cell] of cells.entries()) {
    // Near the end of the cell: the note starts at the line before it.
    const at = pointAt(g, 4 + (cell + 0.8) * THIRD, 60 + (index % 3));
    await page.mouse.click(at.x, at.y);
    await expect(page.getByTestId("pianoroll-note")).toHaveCount(index + 1);
  }
  const notes = await spans(agent, clipId);
  expect(notes.map(([, start]) => start)).toEqual(cells.map((cell) => near(cell * THIRD)));
  for (const [, start, length] of notes) {
    expect(length).toBeCloseTo(THIRD, 8);
    // Up to the next line, not over it.
    expect(Math.round((start + length) * 1e9)).toBe(
      Math.round(Math.round((start + length) * 3) * THIRD * 1e9),
    );
  }
  await expectLines(page, g, 65, [4.1, 11.9], multiples(THIRD, 4.1, 11.9));
  await saveScreenshot(page, "T-173", "triplet-grid");

  // A drag ends on the lines too.
  await drag(page, pointAt(g, 4 + 2.1, 58), pointAt(g, 4 + 3.72, 58));
  await expect
    .poll(async () => (await spans(agent, clipId)).find(([pitch]) => pitch === 58))
    .toEqual([58, 2, near(5 * THIRD)]);
});

for (const [label, step] of [
  ["1/1", 4],
  ["1/2 triplet", 4 / 3],
  ["1/4", 1],
  ["1/4 triplet", 2 / 3],
  ["1/16", 0.25],
  ["1/16 triplet", 1 / 6],
  ["1/32", 0.125],
] as const) {
  test(`T-173 AC1 grid ${label}: lines, drawing, arrow keys and quantize`, async ({ page, agent }) => {
    const { clipId, noteIds } = await openClipWithNotes(page, agent, [
      { pitch: 62, start: 3.9, length: 0.5 },
    ]);
    const g = await chooseGrid(page, label);
    expect(g.snapStep).toBeCloseTo(step, 12);
    // Bar lines are always there.
    const lines = [...new Set([...multiples(step, 0.05, 7.95), 4].map((beat) => beat.toFixed(6)))];
    await expectLines(
      page,
      g,
      65,
      [0.05, 7.95],
      lines.map(Number).sort((a, b) => a - b),
    );

    const at = pointAt(g, 4.05, 60);
    await page.mouse.dblclick(at.x, at.y);
    const start = Math.floor(4.05 / step) * step;
    const drawn = async (pitch: number): Promise<number[]> =>
      (await spans(agent, clipId)).filter(([p]) => p === pitch).flatMap(([, from, length]) => [from, length]);
    await expect.poll(() => drawn(60)).toEqual([near(start), near(step)]);
    await expect(page.locator('[data-testid="pianoroll-note"][data-selected="true"]')).toHaveCount(1);
    await page.keyboard.press("ArrowLeft");
    await expect.poll(() => drawn(60)).toEqual([near(start - step), near(step)]);

    await pianoNote(page, noteIds[0] ?? "").click();
    await page.keyboard.press("Control+u");
    await expect.poll(() => drawn(62)).toEqual([near(Math.round(3.9 / step) * step), 0.5]);
  });
}

test("T-173 AC1 triplets count from the song start, also in 7/8 and across bar lines", async ({
  page,
  agent,
}) => {
  // Bars of 3.5 beats: from the second bar on, the bar lines lie between the triplet lines.
  await agent.call("transport.setTimeSignature", { numerator: 7, denominator: 8 });
  const { clipId } = await openClipWithNotes(page, agent, [], { start: 3.5, length: 7 });
  const g = await chooseGrid(page, "1/4 triplet");
  const step = 2 / 3;
  await expectLines(
    page,
    g,
    65,
    [3.55, 10.45],
    [...multiples(step, 3.55, 10.45), 7].sort((a, b) => a - b),
  );
  await page.getByTestId("pianoroll-draw").click();
  // Song beats: in the cell that begins before the clip, and in the one that contains the bar line at 7.
  for (const [beat, pitch] of [
    [3.8, 60],
    [7.2, 62],
  ] as const) {
    const at = pointAt(g, beat, pitch);
    await page.mouse.click(at.x, at.y);
  }
  await expectSpans(agent, clipId, [
    [60, 0, 0.666666667],
    [62, near(10 * step - 3.5), near(step)],
  ]);
  await saveScreenshot(page, "T-173", "triplets-7-8");
});

test("T-173 AC1 a note moved by 1/3 beat many times stays exact, and every step is an undo step", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 1 }], {
    length: 16,
  });
  await chooseGrid(page, "1/8 triplet");
  await pianoNote(page, noteIds[0] ?? "").click();
  for (let count = 0; count < 45; count++) await page.keyboard.press("ArrowRight");
  await expectSpans(agent, clipId, [[60, 15, 1]]);
  // The next grid step is still inside the clip, the one after two more is not.
  for (let count = 0; count < 5; count++) await page.keyboard.press("ArrowRight");
  await expectSpans(agent, clipId, [[60, 15.666666667, 1]]);
  expect(await undoSteps(agent)).toBe(3 + 47);
});

test("T-173 AC1 the chosen grid is remembered, keeps its step when zooming, and sets the length of the next note", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, []);
  const list = page.getByTestId("pianoroll-grid-choice");
  await expect(list.locator("option:checked")).toHaveText("Adaptive");
  const adaptive = await geometry(page);
  await page.getByTestId("pianoroll-draw").click();
  await drag(page, pointAt(adaptive, 1.1, 60), pointAt(adaptive, 2.4, 60));
  await expectSpans(agent, clipId, [[60, 1, 1.5]]);

  // Not the length used last with the other grid.
  await chooseGrid(page, "1/2");
  await page.getByRole("button", { name: "Zoom in horizontally" }).click();
  await expect.poll(async () => (await geometry(page)).pixelsPerBeat).toBe(2 * adaptive.pixelsPerBeat);
  const zoomed = await geometry(page);
  expect(zoomed.snapStep).toBe(2);
  const at = pointAt(zoomed, 5.5, 62);
  await page.mouse.click(at.x, at.y);
  await expectSpans(agent, clipId, [
    [60, 1, 1.5],
    [62, 4, 2],
  ]);

  await openUi(page);
  await arrangementClip(page, clipId).dblclick();
  await expect(list.locator("option:checked")).toHaveText("1/2");
  expect((await geometry(page)).snapStep).toBe(2);
  // Delete on the list goes back to the adaptive grid and leaves the notes.
  await list.focus();
  await page.keyboard.press("Delete");
  await expect(list.locator("option:checked")).toHaveText("Adaptive");
  await expect(editor(page)).toHaveAttribute("data-snap-step", String(adaptive.snapStep));
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
});

test("T-173 after a choice with the mouse the note editor has the focus; the keyboard can step through the list", async ({
  page,
  agent,
}) => {
  const { clipId } = await openClipWithNotes(page, agent, [{ pitch: 60, start: 0, length: 1 }]);
  const list = page.getByTestId("pianoroll-grid-choice");
  const chosen = list.locator("option:checked");
  const marker = page.getByTestId("pianoroll-paste-marker");
  const g = await geometry(page);
  const at = pointAt(g, 4.1, 62);
  await page.mouse.click(at.x, at.y);
  await expect(marker).toHaveAttribute("data-beat", "4");
  await editor(page).focus();
  await page.keyboard.press("Control+a");
  await page.keyboard.press("Control+c");

  // The press is the mouse's; the open list itself is drawn by the system, so the choice in it is made by the test.
  await list.dispatchEvent("pointerdown", { button: 0, pointerType: "mouse" });
  await list.focus();
  await list.selectOption({ label: "1/2" });
  await expect(editor(page)).toBeFocused();
  await expect(marker).toHaveAttribute("data-beat", "4");
  await page.keyboard.press("Control+v");
  await expectSpans(agent, clipId, [
    [60, 0, 1],
    [60, 4, 1],
  ]);

  // By keyboard, also after the mouse has pressed on the list without a choice.
  await list.dispatchEvent("pointerdown", { button: 0, pointerType: "mouse" });
  await list.focus();
  for (const label of ["1/2 triplet", "1/4", "1/4 triplet"]) {
    await page.keyboard.press("ArrowDown");
    await expect(chosen).toHaveText(label);
    await expect(list).toBeFocused();
  }
});

test("T-173 AC1 zoomed out, a dense grid draws only some of its lines", async ({ page, agent }) => {
  await openClipWithNotes(page, agent, [], { length: 128 });
  const g = await chooseGrid(page, "1/16 triplet");
  expect(g.snapStep).toBeCloseTo(1 / 6, 12);
  expect(g.pixelsPerBeat).toBeLessThan(16);
  const lines = await drawnLines(page, g, 65, 0.5, 63.5);
  expect(lines.length).toBeGreaterThan(14);
  // Every line is on the grid: with these spacings on whole beats, up to a pixel.
  for (const line of lines) {
    expect(Math.abs(line - Math.round(line)) * g.pixelsPerBeat).toBeLessThanOrEqual(1.5);
  }
});
