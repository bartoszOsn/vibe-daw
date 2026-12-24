// T-202: the panel with the add-track buttons fills the header column from the ruler row (or the last track)
// down, also in a project without tracks, where "No tracks yet" is shown in the timeline part.
import { copyFileSync, mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import { expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");
// Committed copy for docs/reports/T-202.md; refreshed only with VIBE_UPDATE_SCREENSHOTS=1 (ADR-024).
const reportDir = resolve(uiDir, "..", "docs", "reports", "T-202");

const rows = (page: Page) => page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
const addPanel = (page: Page) => page.getByRole("group", { name: "Add track" });
const emptyText = (page: Page) => page.getByText("No tracks yet");

async function boxOf(locator: Locator) {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("element has no bounding box (not rendered)");
  return { ...box, right: box.x + box.width, bottom: box.y + box.height };
}

/** The panel starts exactly where the element above it ends, and reaches the bottom of the arrangement. */
async function expectNoGapBelow(page: Page, above: Locator): Promise<void> {
  const panel = await boxOf(addPanel(page));
  expect(Math.abs(panel.y - (await boxOf(above)).bottom), "gap above the panel").toBeLessThan(0.5);
  const view = page.getByTestId("arrangement-view");
  const contentBottom = await view.evaluate(
    (element) => element.getBoundingClientRect().top + element.scrollHeight - element.scrollTop,
  );
  expect(Math.abs(panel.bottom - contentBottom), "gap below the panel").toBeLessThan(1);
}

test("T-202 AC1 without tracks the add-track panel starts directly below the header (and screenshot)", async ({
  browser,
  agent,
}) => {
  expect((await agent.call("track.list", {})).tracks).toEqual([]);
  const context = await browser.newContext({ viewport: { width: 1280, height: 720 }, deviceScaleFactor: 2 });
  const page = await context.newPage();
  await openUi(page);
  await expect(emptyText(page)).toBeVisible();

  await page.mouse.move(0, 719); // no hover highlight in the image
  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, "T-202-empty-project.png");
  await page.getByTestId("arrangement-view").screenshot({ path });
  if (process.env.VIBE_UPDATE_SCREENSHOTS === "1") {
    mkdirSync(reportDir, { recursive: true });
    copyFileSync(path, resolve(reportDir, "after.png"));
  }

  await expectNoGapBelow(page, page.locator(".ruler-row"));
  await context.close();
});

for (const { width, height } of [
  { width: 1280, height: 720 },
  { width: 640, height: 480 },
]) {
  test(`T-202 AC1 "No tracks yet" stays readable next to the panel at ${width}x${height}, also scrolled`, async ({
    page,
  }) => {
    await page.setViewportSize({ width, height });
    await openUi(page);
    const view = page.getByTestId("arrangement-view");
    const viewBox = await boxOf(view);
    await expectNoGapBelow(page, page.locator(".ruler-row"));

    for (const scrollLeft of [0, 300]) {
      // Zoomed in, the timeline is wider than the view.
      if (scrollLeft > 0) for (let step = 0; step < 3; step++) await page.keyboard.press("+");
      await view.evaluate((element, left) => element.scrollTo({ left }), scrollLeft);
      const text = await boxOf(emptyText(page));
      const panel = await boxOf(addPanel(page));
      expect(text.x).toBeGreaterThanOrEqual(viewBox.x);
      expect(text.right).toBeLessThanOrEqual(panel.x + 0.5);
      expect(text.y).toBeGreaterThanOrEqual((await boxOf(page.locator(".ruler-row"))).bottom - 0.5);
      expect(text.bottom).toBeLessThanOrEqual(viewBox.bottom + 0.5);
    }
  });
}

test("T-202 AC2 no gap with tracks, with only a return track and after deleting the last track", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const { track: midi } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { track: audio } = await agent.call("track.create", { kind: "audio", name: "Vox" });
  await expect(rows(page)).toHaveCount(2);
  await expect(emptyText(page)).toHaveCount(0);
  await expectNoGapBelow(page, rows(page).last());

  await agent.call("track.delete", { trackId: midi.id });
  await agent.call("track.delete", { trackId: audio.id });
  await agent.call("track.create", { kind: "return", name: "Reverb" });
  await expect(rows(page)).toHaveCount(1);
  await expect(rows(page).first()).toHaveAttribute("data-track-kind", "return");
  await expect(emptyText(page)).toHaveCount(0);
  await expectNoGapBelow(page, rows(page).last());

  // The user deletes the last track.
  await rows(page).first().locator(".track-header").click();
  await page.keyboard.press("Delete");
  await expect(rows(page)).toHaveCount(0);
  await expect(emptyText(page)).toBeVisible();
  await expectNoGapBelow(page, page.locator(".ruler-row"));
});

test("T-202 the timeline still takes clicks and file drops in an empty project", async ({ page, agent }) => {
  // The desktop bridge, reduced to file drops (the other members are not used here).
  await page.addInitScript(() => {
    window.vibeNative = {
      version: 1,
      ping: (nonce) => Promise.resolve({ pong: nonce ?? "", app: "mock", version: "0" }),
      chooseAudioFile: () => Promise.resolve(null),
      chooseProjectToOpen: () => Promise.resolve(null),
      chooseProjectSaveLocation: () => Promise.resolve(null),
      onFilesDropped: (listener) => {
        window.__mockDrop = listener;
        return () => undefined;
      },
    };
  });

  // A file dropped on the text or beside it gets the usual answer: there is no audio track to take it.
  for (const beside of [0, 150]) {
    await openUi(page); // a fresh page, so the message is from this drop
    await expect(page.locator(".statusbar-error")).toHaveCount(0);
    const text = await boxOf(emptyText(page));
    const point = { x: text.x + text.width / 2 + beside, y: text.y + text.height / 2 };
    await page.evaluate(({ x, y }) => window.__mockDrop?.({ paths: ["/tmp/loop.wav"], x, y }), point);
    await expect(page.locator(".statusbar-error")).toHaveText(
      "Could not import audio: drop audio files on an audio track",
    );
    await page.mouse.click(point.x, point.y);
  }
  expect((await agent.call("track.list", {})).tracks).toEqual([]);

  // A click on the ruler moves the playhead; the add button works.
  const ruler = await boxOf(page.getByTestId("ruler"));
  await page.mouse.click(ruler.x + 200, ruler.y + ruler.height / 2);
  await expect.poll(async () => (await agent.call("transport.get", {})).position).toBeGreaterThan(0);
  await page.getByRole("button", { name: "Add audio track" }).click();
  await expect(rows(page)).toHaveCount(1);
  await expect(emptyText(page)).toHaveCount(0);
});
