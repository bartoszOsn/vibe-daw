// T-026: Ableton-like layout (transport bar, browser, arrangement, detail view), resizable and collapsible
// panels whose sizes survive a reload.
import { copyFileSync, mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import { expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");
// Committed copies linked from docs/reports/T-026.md; refreshed only with VIBE_UPDATE_SCREENSHOTS=1 (ADR-024).
const reportDir = resolve(uiDir, "..", "docs", "reports", "T-026");

const regions = ["transport-bar", "browser-panel", "arrangement-view", "detail-panel"] as const;
const viewports = [
  { width: 1280, height: 800 },
  { width: 1920, height: 1080 },
] as const;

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

/** Area shared by two boxes; boxes that only touch along an edge share none. */
function overlapArea(a: Box, b: Box): number {
  const width = Math.min(a.x + a.width, b.x + b.width) - Math.max(a.x, b.x);
  const height = Math.min(a.y + a.height, b.y + b.height) - Math.max(a.y, b.y);
  return Math.max(0, width) * Math.max(0, height);
}

const detailHeight = async (page: Page): Promise<number> =>
  (await boxOf(page.getByTestId("detail-panel"))).height;

for (const viewport of viewports) {
  const size = `${viewport.width}x${viewport.height}`;

  test(`T-026 AC1 AC3 four regions without overlap at ${size} (and screenshot)`, async ({
    browser,
    agent,
  }) => {
    const context = await browser.newContext({ viewport, deviceScaleFactor: 1 });
    const page = await context.newPage();
    await agent.call("track.create", { kind: "midi", name: "Drums" });
    await agent.call("track.create", { kind: "midi", name: "Lead Synth" });
    await agent.call("track.create", { kind: "audio", name: "Vocals" });
    await openUi(page);
    await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(3);

    const boxes = new Map<string, Box>();
    for (const id of regions) {
      const region = page.getByTestId(id);
      await expect(region).toBeVisible();
      const box = await boxOf(region);
      // Each region has a real size and lies inside the window.
      expect(box.width, `${id} width`).toBeGreaterThan(20);
      expect(box.height, `${id} height`).toBeGreaterThan(20);
      expect(box.x, `${id} left`).toBeGreaterThanOrEqual(0);
      expect(box.y, `${id} top`).toBeGreaterThanOrEqual(0);
      expect(box.x + box.width, `${id} right`).toBeLessThanOrEqual(viewport.width + 0.5);
      expect(box.y + box.height, `${id} bottom`).toBeLessThanOrEqual(viewport.height + 0.5);
      boxes.set(id, box);
    }
    for (const [i, a] of regions.entries()) {
      for (const b of regions.slice(i + 1)) {
        const area = overlapArea(boxes.get(a) as Box, boxes.get(b) as Box);
        expect(area, `${a} overlaps ${b}`).toBe(0);
      }
    }

    // Ableton arrangement: transport on top, browser left, detail view below the arrangement.
    const transport = boxes.get("transport-bar") as Box;
    const browserBox = boxes.get("browser-panel") as Box;
    const arrangement = boxes.get("arrangement-view") as Box;
    const detail = boxes.get("detail-panel") as Box;
    expect(transport.y + transport.height).toBeLessThanOrEqual(Math.min(browserBox.y, arrangement.y) + 0.5);
    expect(browserBox.x + browserBox.width).toBeLessThanOrEqual(arrangement.x + 0.5);
    expect(arrangement.y + arrangement.height).toBeLessThanOrEqual(detail.y + 0.5);

    // AC3: screenshot for the report (deviceScaleFactor 1, so the PNG is exactly the window size).
    mkdirSync(screenshotDir, { recursive: true });
    const path = resolve(screenshotDir, `T-026-layout-${size}.png`);
    await page.locator(".statusbar-engine-url").evaluate((el) => {
      el.textContent = "ws://127.0.0.1:PORT"; // the engine port is random; keep the image reproducible
    });
    await page.mouse.move(0, viewport.height - 1); // no hover highlight in the image
    await page.screenshot({ path });
    if (process.env.VIBE_UPDATE_SCREENSHOTS === "1") {
      mkdirSync(reportDir, { recursive: true });
      copyFileSync(path, resolve(reportDir, `layout-${size}.png`));
    }
    await test.info().attach(`T-026 layout ${size}`, { path, contentType: "image/png" });
    await context.close();
  });
}

test("T-026 AC2 dragging the splitter changes the detail panel height and it survives a reload", async ({
  page,
}) => {
  await openUi(page);
  const before = await detailHeight(page);
  const splitter = await boxOf(page.getByTestId("splitter-detail"));
  const x = splitter.x + splitter.width / 2;
  const y = splitter.y + splitter.height / 2;

  // Dragging the bar up by 100 px makes the detail panel 100 px taller.
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x, y - 50, { steps: 5 });
  await page.mouse.move(x, y - 100, { steps: 5 });
  await page.mouse.up();
  const after = await detailHeight(page);
  expect(after).toBeCloseTo(before + 100, 0);
  await expect(page.getByTestId("splitter-detail")).toHaveAttribute(
    "aria-valuenow",
    String(Math.round(after)),
  );

  await page.reload();
  await openUi(page);
  expect(await detailHeight(page)).toBeCloseTo(after, 0);
});

test("T-026 detail splitter is limited so the arrangement keeps its minimum height", async ({ page }) => {
  await openUi(page);
  const splitter = await boxOf(page.getByTestId("splitter-detail"));
  const x = splitter.x + splitter.width / 2;
  await page.mouse.move(x, splitter.y + 2);
  await page.mouse.down();
  await page.mouse.move(x, 0, { steps: 10 });
  await page.mouse.up();
  const arrangement = await boxOf(page.getByTestId("arrangement-view"));
  expect(arrangement.height).toBeGreaterThanOrEqual(159.5);
});

test("T-026 splitters work with the keyboard", async ({ page }) => {
  await openUi(page);
  const detailSplitter = page.getByRole("separator", { name: "Resize detail view" });
  const before = await detailHeight(page);
  await detailSplitter.focus();
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("ArrowUp");
  expect(await detailHeight(page)).toBeCloseTo(before + 20, 0);
  await page.keyboard.press("ArrowDown");
  expect(await detailHeight(page)).toBeCloseTo(before + 10, 0);

  const browserSplitter = page.getByRole("separator", { name: "Resize browser" });
  const browserPanel = page.getByTestId("browser-panel");
  const width = (await boxOf(browserPanel)).width;
  await browserSplitter.focus();
  await page.keyboard.press("Shift+ArrowRight");
  expect((await boxOf(browserPanel)).width).toBeCloseTo(width + 50, 0);

  // Enter collapses the panel (WAI-ARIA window splitter pattern).
  await page.keyboard.press("Enter");
  await expect(browserPanel).toHaveAttribute("data-collapsed", "true");
});

test("T-026 dragging the browser splitter resizes the browser", async ({ page }) => {
  await openUi(page);
  const browserPanel = page.getByTestId("browser-panel");
  const width = (await boxOf(browserPanel)).width;
  const splitter = await boxOf(page.getByTestId("splitter-browser"));
  const x = splitter.x + splitter.width / 2;
  const y = splitter.y + splitter.height / 2;
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x + 80, y, { steps: 8 });
  await page.mouse.up();
  expect((await boxOf(browserPanel)).width).toBeCloseTo(width + 80, 0);
});

test("T-026 panels collapse and expand, and the collapsed state survives a reload", async ({ page }) => {
  await openUi(page);
  const browserPanel = page.getByTestId("browser-panel");
  const detailPanel = page.getByTestId("detail-panel");
  const arrangement = page.getByTestId("arrangement-view");
  const expanded = await boxOf(arrangement);

  await page.getByRole("button", { name: "Hide browser" }).click();
  await page.getByRole("button", { name: "Hide detail view" }).click();
  await expect(browserPanel).toHaveAttribute("data-collapsed", "true");
  await expect(detailPanel).toHaveAttribute("data-collapsed", "true");
  await expect(page.getByTestId("splitter-browser")).toHaveCount(0);
  await expect(page.getByTestId("splitter-detail")).toHaveCount(0);
  const collapsed = await boxOf(arrangement);
  expect(collapsed.width).toBeGreaterThan(expanded.width + 100);
  expect(collapsed.height).toBeGreaterThan(expanded.height + 100);

  await page.reload();
  await openUi(page);
  await expect(browserPanel).toHaveAttribute("data-collapsed", "true");
  await expect(detailPanel).toHaveAttribute("data-collapsed", "true");

  await page.getByRole("button", { name: "Show browser" }).click();
  await page.getByRole("button", { name: "Show detail view" }).click();
  await expect(browserPanel).toHaveAttribute("data-collapsed", "false");
  await expect(detailPanel).toHaveAttribute("data-collapsed", "false");
  expect(await boxOf(arrangement)).toEqual(expanded);
});

test("T-026 an invalid stored layout falls back to defaults and limits", async ({ page }) => {
  await page.addInitScript(() => {
    window.localStorage.setItem("vibe-daw.layout.v1", '{"detailHeight":"tall","browserWidth":-5}');
  });
  await openUi(page);
  await expect(page.getByTestId("splitter-detail")).toHaveAttribute("aria-valuenow", "260");
  await expect(page.getByTestId("splitter-browser")).toHaveAttribute("aria-valuenow", "160");
});
