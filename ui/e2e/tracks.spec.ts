import { copyFileSync, mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { expect, openUi, test, uiUrl } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");
// Committed copy linked from the task report (docs/reports/T-011.md). Only refreshed on request
// (VIBE_UPDATE_SCREENSHOTS=1) so a normal test run never dirties the git tree.
const reportScreenshot = resolve(uiDir, "..", "docs", "reports", "T-011-ui-skeleton.png");

test("T-011 AC1 clicking Add MIDI track creates a MIDI track in the engine's track.list", async ({
  page,
  agent,
}) => {
  await openUi(page);
  expect((await agent.call("track.list", {})).tracks).toEqual([]);

  await page.getByRole("button", { name: "Add MIDI track" }).click();

  await expect
    .poll(async () => (await agent.call("track.list", {})).tracks.map(({ name, kind }) => ({ name, kind })))
    .toEqual([{ name: "MIDI 1", kind: "midi" }]);
  const [created] = (await agent.call("track.list", {})).tracks;
  if (created === undefined) throw new Error("track.list is empty");
  const row = page.getByRole("list", { name: "Tracks" }).getByRole("listitem", { name: "MIDI 1" });
  await expect(row).toHaveAttribute("data-track-id", created.id);
  await expect(row).toHaveAttribute("data-track-kind", "midi");
  await expect(row).toContainText("MIDI");

  // The audio button calls the same command with kind "audio".
  await page.getByRole("button", { name: "Add audio track" }).click();
  await expect
    .poll(async () => (await agent.call("track.list", {})).tracks.map(({ name, kind }) => ({ name, kind })))
    .toEqual([
      { name: "MIDI 1", kind: "midi" },
      { name: "Audio 1", kind: "audio" },
    ]);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(2);
});

test("T-011 AC2 a track created via RPC appears in the UI within 500 ms", async ({ page, agent }) => {
  await openUi(page);
  const rows = page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
  await expect(rows).toHaveCount(0);

  const started = performance.now();
  const { track } = await agent.call("track.create", { kind: "audio", name: "Agent Bass" });
  const row = page.getByRole("listitem", { name: "Agent Bass" });
  await expect(row).toBeVisible({ timeout: 500 });
  const elapsedMs = performance.now() - started;
  test.info().annotations.push({ type: "AC2 latency", description: `${elapsedMs.toFixed(1)} ms` });
  console.log(`T-011 AC2: track visible in the UI ${elapsedMs.toFixed(1)} ms after track.create was sent`);
  expect(elapsedMs).toBeLessThan(500);
  await expect(row).toHaveAttribute("data-track-id", track.id);
  await expect(row).toHaveAttribute("data-track-kind", "audio");

  // Changes from undo (another command) reach the UI the same way.
  await agent.call("edit.undo", {});
  await expect(rows).toHaveCount(0, { timeout: 500 });
});

test("T-011 AC3 screenshot of the UI skeleton", async ({ browser, agent }) => {
  const context = await browser.newContext({ viewport: { width: 1280, height: 720 }, deviceScaleFactor: 2 });
  const page = await context.newPage();
  await openUi(page);
  await page.getByRole("button", { name: "Add MIDI track" }).click();
  await page.getByRole("button", { name: "Add audio track" }).click();
  await agent.call("track.create", { kind: "midi", name: "Lead Synth" });
  await agent.call("track.create", { kind: "audio", name: "Agent Bass" });
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(4);

  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, "T-011-ui-skeleton.png");
  // The engine listens on a random port; show a fixed placeholder so the image is reproducible.
  await page.locator(".statusbar-engine-url").evaluate((el) => {
    el.textContent = "ws://127.0.0.1:PORT";
  });
  await page.screenshot({ path });
  if (process.env.VIBE_UPDATE_SCREENSHOTS === "1") copyFileSync(path, reportScreenshot);
  await test.info().attach("T-011 UI skeleton", { path, contentType: "image/png" });
  await context.close();
});

test("T-011 connection status shows Disconnected when the engine is unreachable", async ({ page }) => {
  // Port 9 (discard) on loopback is not the engine; the UI must report it and keep retrying.
  await page.goto(`${uiUrl()}/?engine=${encodeURIComponent("ws://127.0.0.1:9")}`);
  // The status alternates between Connecting… and Disconnected while retrying; Disconnected must be
  // reached (the first reconnect delay is 250 ms, so it stays shown long enough to be observed).
  await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Disconnected", {
    timeout: 5_000,
  });
  await expect(page.getByRole("button", { name: "Add MIDI track" })).toBeDisabled();
});
