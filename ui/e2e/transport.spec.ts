// T-032: transport bar (play/stop with Space, position display, tempo and time signature fields, loop
// toggle), loop brace in the ruler, playhead and click-on-ruler to set the position. Every check reads the
// engine's state through a separate RPC client (the "agent"), so the UI is proven to go through commands.
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const screenshotDir = resolve(uiDir, "test-results");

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

const transportGroup = (page: Page): Locator => page.getByRole("group", { name: "Transport" });
const rulerBar = (page: Page, bar: number): Locator => page.getByTestId(`ruler-bar-${String(bar)}`);

/** Moves keyboard focus to the page body (no button or field focused), like clicking empty space. */
async function focusBody(page: Page): Promise<void> {
  await page.evaluate(() => {
    if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  });
}

test.afterEach(async ({ agent }) => {
  await agent.call("transport.stop", {});
});

test("T-032 AC1 Space starts playback, the playhead moves right over 1 s, Space again pauses", async ({
  page,
  agent,
}) => {
  await agent.call("track.create", { kind: "midi", name: "Keys" });
  await openUi(page);
  const playhead = page.getByTestId("playhead");
  await expect(playhead).toHaveAttribute("data-position", "0");
  await expect(page.getByTestId("position-display")).toHaveText("1.1.1");
  await focusBody(page);

  await page.keyboard.press("Space");
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(true);
  await expect(transportGroup(page).getByRole("button", { name: "Pause" })).toBeVisible();
  await expect(playhead).toHaveAttribute("data-playing", "true");
  const x0 = (await boxOf(playhead)).x;
  await page.waitForTimeout(1000);
  const x1 = (await boxOf(playhead)).x;
  console.log(`T-032 AC1: playhead x ${x0.toFixed(1)} -> ${x1.toFixed(1)} px after 1 s`);
  // 120 BPM at 16 px/beat: about 32 px per second.
  expect(x1).toBeGreaterThan(x0 + 10);
  // The display follows the playhead too (past 1.1.1).
  await expect(page.getByTestId("position-display")).not.toHaveText("1.1.1");

  await page.keyboard.press("Space");
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(false);
  await expect(transportGroup(page).getByRole("button", { name: "Play" })).toBeVisible();
  // Paused: the playhead stays where the engine stopped (ADR-030, T-189).
  expect((await agent.call("transport.get", {})).position).toBeGreaterThan(0.5);
  const stopped = await agent.call("transport.get", {});
  await expect(playhead).toHaveAttribute("data-position", String(stopped.position));
  const xStopped = (await boxOf(playhead)).x;
  await page.waitForTimeout(300);
  expect((await boxOf(playhead)).x).toBe(xStopped);
});

test("T-032 AC1 Space on a focused button toggles playback once and does not click the button", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const addMidi = page.getByRole("button", { name: "Add MIDI track" });
  await addMidi.focus();
  await page.keyboard.press("Space");
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(true);
  await page.waitForTimeout(200);
  expect((await agent.call("project.get", {})).tracks).toHaveLength(0);
  await page.keyboard.press("Space");
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(false);
});

test("T-032 AC1 Space does not toggle playback while typing in a text field", async ({ page, agent }) => {
  await openUi(page);
  const tempo = transportGroup(page).getByLabel("Tempo");
  await tempo.click();
  await page.keyboard.press("Space");
  await page.waitForTimeout(300);
  expect((await agent.call("transport.get", {})).playing).toBe(false);
  await page.keyboard.press("Escape");
  await expect(tempo).toHaveValue("120.00");
});

test("T-032 AC1 the Play and Stop buttons and an agent's transport.play are reflected in the UI", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await transportGroup(page).getByRole("button", { name: "Play" }).click();
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(true);
  await transportGroup(page).getByRole("button", { name: "Stop" }).click();
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(false);

  // Playback started by another client (the AI agent) moves the UI's playhead as well.
  await agent.call("transport.play", {});
  await expect(page.getByTestId("playhead")).toHaveAttribute("data-playing", "true");
  await expect
    .poll(async () => Number(await page.getByTestId("playhead").getAttribute("data-position")))
    .toBeGreaterThan(0.5);
});

/** The playhead position once the UI shows the engine's stopped state. */
async function stoppedPosition(page: Page, agent: EngineClient): Promise<number> {
  await expect(transportGroup(page).getByRole("button", { name: "Play" })).toBeVisible();
  const state = await agent.call("transport.get", {});
  expect(state.playing).toBe(false);
  await expect(page.getByTestId("playhead")).toHaveAttribute("data-position", String(state.position));
  return state.position;
}

test("T-189 AC1 Play, Pause, Play, Stop from beat 8, then Stop again goes to the song start", async ({
  page,
  agent,
}) => {
  await agent.call("transport.setPosition", { position: 8 });
  await openUi(page);
  const bar = transportGroup(page);
  const past = (beat: number) =>
    expect.poll(async () => (await agent.call("transport.get", {})).position).toBeGreaterThan(beat);

  await bar.getByRole("button", { name: "Play" }).click();
  await past(8.5);
  await bar.getByRole("button", { name: "Pause" }).click();
  const paused = await stoppedPosition(page, agent);
  expect(paused).toBeGreaterThan(8.5);

  await bar.getByRole("button", { name: "Play" }).click();
  await past(paused + 0.5);
  await bar.getByRole("button", { name: "Stop" }).click();
  expect(await stoppedPosition(page, agent)).toBeCloseTo(paused, 5);

  await bar.getByRole("button", { name: "Stop" }).click();
  await expect(page.getByTestId("playhead")).toHaveAttribute("data-position", "0");
  await expect(page.getByTestId("position-display")).toHaveText("1.1.1");
});

test("T-189 AC2 the button shows Pause while an agent plays, Space toggles the same way", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const bar = transportGroup(page);
  const play = bar.getByRole("button", { name: "Play" });
  const pause = bar.getByRole("button", { name: "Pause" });
  await expect(play).toBeVisible();
  await expect(pause).toHaveCount(0);
  mkdirSync(screenshotDir, { recursive: true });
  await bar.screenshot({ path: resolve(screenshotDir, "T-189-stopped.png") });

  await agent.call("transport.play", {});
  await expect(pause).toBeVisible();
  await expect(play).toHaveCount(0);
  await page.screenshot({ path: resolve(screenshotDir, "T-189-playing.png") });
  await bar.screenshot({ path: resolve(screenshotDir, "T-189-playing-bar.png") });

  await focusBody(page);
  await expect.poll(async () => (await agent.call("transport.get", {})).position).toBeGreaterThan(0.5);
  await page.keyboard.press("Space");
  const paused = await stoppedPosition(page, agent);
  expect(paused).toBeGreaterThan(0.5);
  await page.keyboard.press("Space");
  await expect(pause).toBeVisible();

  await agent.call("transport.pause", {});
  await expect(play).toBeVisible();
  await expect(pause).toHaveCount(0);
});

test("T-032 playhead updates at >= 20 Hz during playback without re-rendering the track lanes", async ({
  page,
  agent,
}) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  await agent.call("clip.createMidi", { trackId: track.id, start: 0, length: 8, name: "Riff" });
  await openUi(page);
  await expect(page.getByTestId("clip")).toHaveCount(1);
  await agent.call("transport.play", {});
  await expect(page.getByTestId("playhead")).toHaveAttribute("data-playing", "true");

  const counts = await page.evaluate(async () => {
    const playhead = document.querySelector('[data-testid="playhead"]');
    const tracks = document.querySelector(".tracks");
    const ruler = document.querySelector('[data-testid="ruler"]');
    if (playhead === null || tracks === null || ruler === null) throw new Error("missing elements");
    let playheadUpdates = 0;
    let trackMutations = 0;
    let rulerMarkMutations = 0;
    const playheadObserver = new MutationObserver((records) => {
      playheadUpdates += records.filter((r) => r.attributeName === "data-position").length;
    });
    const tracksObserver = new MutationObserver((records) => {
      trackMutations += records.length;
    });
    const rulerObserver = new MutationObserver((records) => {
      // Only the ruler's own marks; the playhead marker inside it is expected to move.
      rulerMarkMutations += records.filter(
        (r) => !(r.target instanceof Element && r.target.classList.contains("ruler-playhead")),
      ).length;
    });
    playheadObserver.observe(playhead, { attributes: true });
    tracksObserver.observe(tracks, { attributes: true, childList: true, subtree: true, characterData: true });
    rulerObserver.observe(ruler, { attributes: true, childList: true, subtree: true });
    await new Promise((done) => setTimeout(done, 1000));
    playheadObserver.disconnect();
    tracksObserver.disconnect();
    rulerObserver.disconnect();
    return { playheadUpdates, trackMutations, rulerMarkMutations };
  });
  console.log(`T-032 playhead: ${String(counts.playheadUpdates)} updates in 1 s`);
  test
    .info()
    .annotations.push({ type: "playhead rate", description: `${String(counts.playheadUpdates)} Hz` });
  expect(counts.playheadUpdates).toBeGreaterThanOrEqual(20);
  expect(counts.trackMutations).toBe(0);
  expect(counts.rulerMarkMutations).toBe(0);
});

test("T-032 AC2 typing 100 in the tempo field sets project.get tempoBpm to 100", async ({ page, agent }) => {
  await openUi(page);
  const tempo = transportGroup(page).getByLabel("Tempo");
  await expect(tempo).toHaveValue("120.00");
  await tempo.click();
  await page.keyboard.press("ControlOrMeta+a");
  await page.keyboard.type("100");
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await agent.call("project.get", {})).tempoBpm).toBe(100);
  await expect(tempo).toHaveValue("100.00");

  // Leaving the field (Tab) also commits; an invalid entry is not sent and the engine's value comes back.
  await tempo.fill("128.5");
  await tempo.press("Tab");
  await expect.poll(async () => (await agent.call("project.get", {})).tempoBpm).toBe(128.5);
  await tempo.fill("abc");
  await tempo.press("Enter");
  await expect(tempo).toHaveValue("128.50");
  await tempo.fill("5000");
  await tempo.press("Enter");
  await expect(tempo).toHaveValue("128.50");
  expect((await agent.call("project.get", {})).tempoBpm).toBe(128.5);

  // Escape discards the edit; a change by the agent shows up in the field.
  await tempo.fill("90");
  await tempo.press("Escape");
  await expect(tempo).toHaveValue("128.50");
  await agent.call("transport.setTempo", { tempoBpm: 140 });
  await expect(tempo).toHaveValue("140.00");
  // The tempo change is one undo step like any other command.
  await agent.call("edit.undo", {});
  await expect(tempo).toHaveValue("128.50");
});

test("T-032 review #1 a focused but unedited tempo field does not revert an agent's tempo change on blur", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const tempo = transportGroup(page).getByLabel("Tempo");
  await expect(tempo).toHaveValue("120.00");
  await tempo.focus();
  await agent.call("transport.setTempo", { tempoBpm: 140 });
  // While not edited, the focused field shows the engine's live value.
  await expect(tempo).toHaveValue("140.00");
  await tempo.blur();
  await page.waitForTimeout(300);
  expect((await agent.call("project.get", {})).tempoBpm).toBe(140);
  await expect(tempo).toHaveValue("140.00");
  // Nothing was sent by the UI: one undo goes back to 120 (the agent's change only).
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await agent.call("project.get", {})).tempoBpm).toBe(120);

  // Same for the time signature field.
  const signature = transportGroup(page).getByLabel("Time signature");
  await signature.focus();
  await agent.call("transport.setTimeSignature", { numerator: 3, denominator: 4 });
  await expect(signature).toHaveValue("3/4");
  await signature.press("Tab");
  await page.waitForTimeout(300);
  expect((await agent.call("project.get", {})).timeSignature).toEqual({ numerator: 3, denominator: 4 });
});

test("T-032 the time signature field sets the project time signature", async ({ page, agent }) => {
  await openUi(page);
  const signature = transportGroup(page).getByLabel("Time signature");
  await expect(signature).toHaveValue("4/4");
  await signature.fill("6/8");
  await signature.press("Enter");
  await expect
    .poll(async () => (await agent.call("project.get", {})).timeSignature)
    .toEqual({ numerator: 6, denominator: 8 });
  await expect(signature).toHaveValue("6/8");
  await expect(page.getByTestId("ruler")).toHaveAttribute("data-time-signature", "6/8");
  await signature.fill("7/5");
  await signature.press("Enter");
  await expect(signature).toHaveValue("6/8");
  expect((await agent.call("project.get", {})).timeSignature).toEqual({ numerator: 6, denominator: 8 });
});

test("T-032 the position display shows bars.beats.sixteenths of the engine's playhead", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const display = page.getByTestId("position-display");
  await agent.call("transport.setPosition", { position: 4.5 });
  await expect(display).toHaveText("2.1.3");
  await agent.call("transport.setPosition", { position: 7.75 });
  await expect(display).toHaveText("2.4.4");
  await agent.call("transport.setTimeSignature", { numerator: 3, denominator: 4 });
  await expect(display).toHaveText("3.2.4"); // 7.75 beats in 3/4: bar 3 starts at beat 6
});

test("T-032 clicking the ruler at bar 2 moves the playhead to beat 4", async ({ page, agent }) => {
  await openUi(page);
  const bar2 = await boxOf(rulerBar(page, 2));
  const ruler = await boxOf(page.getByTestId("ruler"));
  // A click slightly right of the bar line snaps to it.
  await page.mouse.click(bar2.x + 3, ruler.y + ruler.height / 2);
  await expect.poll(async () => (await agent.call("transport.get", {})).position).toBe(4);
  const playhead = page.getByTestId("playhead");
  await expect(playhead).toHaveAttribute("data-position", "4");
  expect(Math.abs((await boxOf(playhead)).x - bar2.x)).toBeLessThanOrEqual(1);
  await expect(page.getByTestId("position-display")).toHaveText("2.1.1");
});

test("T-032 AC3 dragging the loop brace from bar 1 to bar 3 sets the loop to 0-8 beats", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const brace = page.getByTestId("loop-brace");
  // New project: loop 0-16 beats, off (ADR-030).
  await expect(brace).toHaveAttribute("data-start", "0");
  await expect(brace).toHaveAttribute("data-length", "16");
  const strip = await boxOf(page.getByTestId("loop-strip"));
  const bar1 = await boxOf(rulerBar(page, 1));
  const bar3 = await boxOf(rulerBar(page, 3));
  const y = strip.y + strip.height / 2;

  await page.mouse.move(bar1.x + 1, y);
  await page.mouse.down();
  await page.mouse.move((bar1.x + bar3.x) / 2, y, { steps: 5 });
  await page.mouse.move(bar3.x + 1, y, { steps: 5 });
  // While dragging the brace shows the new range before anything is sent.
  await expect(brace).toHaveAttribute("data-length", "8");
  await page.mouse.up();

  await expect
    .poll(async () => (await agent.call("transport.get", {})).loop)
    .toEqual({ enabled: false, start: 0, length: 8 });
  await expect(brace).toHaveAttribute("data-start", "0");
  await expect(brace).toHaveAttribute("data-length", "8");
  const braceBox = await boxOf(brace);
  expect(Math.abs(braceBox.x - bar1.x)).toBeLessThanOrEqual(1);
  expect(Math.abs(braceBox.x + braceBox.width - bar3.x)).toBeLessThanOrEqual(1);
  // The drag is one undo step.
  await agent.call("edit.undo", {});
  await expect(brace).toHaveAttribute("data-length", "16");
});

test("T-032 the loop brace grip resizes the loop and the Loop button switches looping on", async ({
  page,
  agent,
}) => {
  await agent.call("transport.setLoop", { start: 4, length: 8 });
  await openUi(page);
  const brace = page.getByTestId("loop-brace");
  await expect(brace).toHaveAttribute("data-start", "4");
  const grip = await boxOf(page.getByTestId("loop-grip-end"));
  const bar5 = await boxOf(rulerBar(page, 5));
  await page.mouse.move(grip.x + grip.width / 2, grip.y + grip.height / 2);
  await page.mouse.down();
  await page.mouse.move(bar5.x + 2, grip.y + grip.height / 2, { steps: 8 });
  await page.mouse.up();
  await expect
    .poll(async () => (await agent.call("transport.get", {})).loop)
    .toEqual({ enabled: false, start: 4, length: 12 });

  const loopButton = transportGroup(page).getByRole("button", { name: "Loop" });
  await expect(loopButton).toHaveAttribute("aria-pressed", "false");
  await loopButton.click();
  await expect.poll(async () => (await agent.call("transport.get", {})).loop.enabled).toBe(true);
  await expect(loopButton).toHaveAttribute("aria-pressed", "true");
  await expect(brace).toHaveAttribute("data-enabled", "true");

  // A plain click in the strip (no drag) leaves the loop alone.
  const strip = await boxOf(page.getByTestId("loop-strip"));
  await page.mouse.click(strip.x + strip.width - 20, strip.y + strip.height / 2);
  await page.waitForTimeout(200);
  expect((await agent.call("transport.get", {})).loop).toEqual({ enabled: true, start: 4, length: 12 });
});

test("T-032 review #4 two quick clicks on Loop switch looping on and off again", async ({ page, agent }) => {
  await openUi(page);
  const loopButton = transportGroup(page).getByRole("button", { name: "Loop" });
  await expect(loopButton).toHaveAttribute("aria-pressed", "false");
  await loopButton.dblclick();
  await page.waitForTimeout(300);
  expect((await agent.call("transport.get", {})).loop.enabled).toBe(false);
  await expect(loopButton).toHaveAttribute("aria-pressed", "false");
  await loopButton.click();
  await expect.poll(async () => (await agent.call("transport.get", {})).loop.enabled).toBe(true);
  await expect(loopButton).toHaveAttribute("aria-pressed", "true");
});

test("T-032 review #3 the loop brace keeps the dragged range until the engine's loop arrives", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const brace = page.getByTestId("loop-brace");
  await expect(brace).toHaveAttribute("data-length", "16");
  const strip = await boxOf(page.getByTestId("loop-strip"));
  const bar1 = await boxOf(rulerBar(page, 1));
  const bar3 = await boxOf(rulerBar(page, 3));
  const y = strip.y + strip.height / 2;
  await page.mouse.move(bar1.x + 1, y);
  await page.mouse.down();
  await page.mouse.move(bar3.x + 1, y, { steps: 8 });
  await expect(brace).toHaveAttribute("data-length", "8");
  // Record every length the brace shows from the release on.
  await page.evaluate(() => {
    const element = document.querySelector('[data-testid="loop-brace"]');
    if (element === null) throw new Error("no loop brace");
    const seen: string[] = [];
    (window as unknown as { seenLoopLengths: string[] }).seenLoopLengths = seen;
    new MutationObserver(() => seen.push(element.getAttribute("data-length") ?? "")).observe(element, {
      attributes: true,
      attributeFilter: ["data-length"],
    });
  });
  await page.mouse.up();
  await expect
    .poll(async () => (await agent.call("transport.get", {})).loop)
    .toEqual({ enabled: false, start: 0, length: 8 });
  await page.waitForTimeout(200);
  await expect(brace).toHaveAttribute("data-length", "8");
  const seen = await page.evaluate(
    () => (window as unknown as { seenLoopLengths: string[] }).seenLoopLengths,
  );
  expect(seen).not.toContain("16");
});

test("T-032 review #3 after a tempo commit the field shows the new value and an undo brings back the old one", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const tempo = transportGroup(page).getByLabel("Tempo");
  await expect(tempo).toHaveValue("120.00");
  await tempo.fill("100");
  await tempo.press("Enter");
  // The sent value is shown right away, formatted as the engine reports it.
  await expect(tempo).toHaveValue("100.00", { timeout: 100 });
  await expect.poll(async () => (await agent.call("project.get", {})).tempoBpm).toBe(100);
  await agent.call("edit.undo", {});
  await expect(tempo).toHaveValue("120.00");
  await page.waitForTimeout(200);
  await expect(tempo).toHaveValue("120.00");
});

test("T-032 transport bar, loop brace and playhead screenshot", async ({ page, agent }) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  await agent.call("clip.createMidi", { trackId: track.id, start: 0, length: 16, name: "Chords" });
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 8 });
  await agent.call("transport.setPosition", { position: 2 });
  await openUi(page);
  await expect(page.getByTestId("playhead")).toHaveAttribute("data-position", "2");
  mkdirSync(screenshotDir, { recursive: true });
  const path = resolve(screenshotDir, "T-032-transport.png");
  await page.screenshot({ path });
  await test.info().attach("T-032 transport", { path, contentType: "image/png" });
});
