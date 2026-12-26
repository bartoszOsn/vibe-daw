// T-166: another track on the EQ graph. AC1 where both hide each other is marked, and no longer after an EQ cut; AC2 the
// choice lists all other tracks and groups and ends with the track. Also when the choice stays and ends, what is
// watched, and tracks that cannot be compared or heard.
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";
import { picture, set, toneFile } from "./panelHelpers";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-166");

async function screenshot(target: Page | Locator, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await target.screenshot({ path: resolve(reportDir, name) });
}

let folder = "";
test.beforeAll(() => {
  folder = mkdtempSync(join(tmpdir(), "vibe-compare-"));
});
test.afterAll(() => rmSync(folder, { recursive: true, force: true }));

const tones = (from: number, to: number, step: number): number[] =>
  Array.from({ length: Math.floor((to - from) / step) + 1 }, (_, index) => from + index * step);

async function audioTrack(agent: EngineClient, name: string, sound?: number[]): Promise<string> {
  const { track } = await agent.call("track.create", { kind: "audio", name });
  if (sound !== undefined) {
    const filePath = toneFile(folder, 2, sound, 0.02);
    await agent.call("clip.importAudio", { trackId: track.id, filePath, start: 0 });
  }
  return track.id;
}

async function addEq(agent: EngineClient, trackId: string): Promise<string> {
  return (await agent.call("device.addEffect", { trackId, pluginId: "eq" })).device.id;
}

async function playLoop(agent: EngineClient): Promise<void> {
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 4 });
  await agent.call("transport.play", {});
}

/** Vocals and Guitar share 200-400 Hz; each has a range of its own as well. The EQ is on the vocals. */
async function twoTracks(page: Page, agent: EngineClient) {
  const vocals = await audioTrack(agent, "Vocals", [...tones(200, 400, 10), ...tones(2000, 4000, 100)]);
  const guitar = await audioTrack(agent, "Guitar", [...tones(200, 400, 10), ...tones(60, 100, 10)]);
  const eq = await addEq(agent, vocals);
  await openUi(page);
  await page.getByTestId(`track-header-${vocals}`).click();
  return { vocals, guitar, eq, ...panelOf(page, eq) };
}

const panelOf = (page: Page, eq: string) => ({
  device: page.getByTestId(`device-${eq}`),
  canvas: page.getByTestId(`spectrum-${eq}`),
  choice: page.getByRole("combobox", { name: "EQ compare with track" }),
  note: page.getByTestId(`eq-compare-note-${eq}`),
});

/** The marked bands in Hz, read from the screen: the bars at the top of the graph, where no spectrum of these sounds
    reaches. */
const markedBands = (canvas: Locator): Promise<[number, number][]> =>
  canvas.evaluate((element: HTMLCanvasElement) => {
    const { width } = element;
    const row = element.getContext("2d")?.getImageData(0, 1, width, 1).data ?? [];
    const hz = (x: number): number => 20 * 1000 ** (x / width);
    const bands: [number, number][] = [];
    let start: number | null = null;
    for (let x = 0; x <= width; x += 1) {
      const [red = 0, , blue = 0, alpha = 0] = [...row.slice(4 * x, 4 * x + 4)];
      const marked = alpha > 128 && red > 2 * blue;
      if (marked) start ??= x;
      else if (start !== null) {
        bands.push([hz(start), hz(x)]);
        start = null;
      }
    }
    return bands;
  });

/** The targets the page watches now, as "track:3" or "device:4". */
function watchedTargets(page: Page): Set<string> {
  const watched = new Set<string>();
  page.on("websocket", (socket) => {
    watched.clear();
    socket.on("framesent", ({ payload }) => {
      const { method, params } = JSON.parse(String(payload)) as {
        method: string;
        params: { deviceId?: string; trackId?: string };
      };
      const target =
        params.deviceId === undefined ? `track:${params.trackId ?? ""}` : `device:${params.deviceId}`;
      if (method === "live.watch") watched.add(target);
      if (method === "live.unwatch") watched.delete(target);
    });
  });
  return watched;
}

test("T-166 AC1 the shared 200-400 Hz are marked, and no longer after an EQ cut there", async ({
  page,
  agent,
}) => {
  const { eq, device, canvas, choice } = await twoTracks(page, agent);
  await playLoop(agent);
  await expect.poll(async () => (await picture(canvas)).painted).toBeGreaterThan(500);
  expect(await markedBands(canvas)).toEqual([]);
  await choice.selectOption("Guitar");

  await expect.poll(async () => (await markedBands(canvas)).length, { timeout: 10_000 }).toBe(1);
  await page.waitForTimeout(1500);
  const pixel = await canvas.evaluate((element: HTMLCanvasElement) => 1000 ** (1 / element.width));
  // One area that covers the range, up to the rounding to pixels, and at most a sixth of an octave more. It stands still: read many times while the sound goes on.
  for (let i = 0; i < 20; i += 1) {
    const bands = await markedBands(canvas);
    expect(bands).toHaveLength(1);
    const [low, high] = bands[0] ?? [0, 0];
    expect(low).toBeLessThanOrEqual(200 * pixel);
    expect(high).toBeGreaterThanOrEqual(400 / pixel);
    expect(low).toBeGreaterThan(200 / 2 ** (1 / 6));
    expect(high).toBeLessThan(400 * 2 ** (1 / 6));
    await page.waitForTimeout(100);
  }
  await screenshot(page, "eq-collision.png");
  await screenshot(device, "eq-collision-panel.png");

  await set(agent, eq, { mid1Freq: 283, mid1Q: 0.8, mid1Gain: -18 });
  await expect.poll(() => markedBands(canvas), { timeout: 10_000 }).toEqual([]);
  await page.waitForTimeout(1000);
  for (let i = 0; i < 10; i += 1) {
    expect(await markedBands(canvas)).toEqual([]);
    await page.waitForTimeout(50);
  }
  await screenshot(device, "eq-after-cut.png");

  // It returns with the gain, and ends with the sound.
  await agent.call("edit.undo", {});
  await expect.poll(async () => (await markedBands(canvas)).length, { timeout: 10_000 }).toBe(1);
  await agent.call("transport.stop", {});
  await expect.poll(async () => (await picture(canvas)).painted, { timeout: 10_000 }).toBe(0);
});

test("T-166 AC2 the choice lists all other tracks and groups, and clears when the track is deleted", async ({
  page,
  agent,
}) => {
  const watched = watchedTargets(page);
  const vocals = await audioTrack(agent, "Vocals");
  const { track: bass } = await agent.call("track.create", { kind: "midi", name: "Bass" });
  const kick = await audioTrack(agent, "Kick");
  const { group } = await agent.call("track.group", { trackIds: [kick], name: "Drums" });
  await agent.call("track.create", { kind: "return", name: "Room" });
  const eq = await addEq(agent, vocals);
  await openUi(page);
  await page.getByTestId(`track-header-${vocals}`).click();
  const { choice } = panelOf(page, eq);
  const listed = async () => (await choice.locator("option").allTextContents()).map((text) => text.trim());
  await expect.poll(listed).toEqual(["None", "Bass", "Drums", "Kick", "Room"]);
  await expect(choice.locator("option:checked")).toHaveText("None");

  // It follows the project.
  await agent.call("track.rename", { trackId: bass.id, name: "Sub" });
  const lead = await audioTrack(agent, "Lead");
  await expect
    .poll(async () => (await listed()).sort())
    .toEqual(["None", "Sub", "Drums", "Kick", "Room", "Lead"].sort());

  await choice.selectOption("Lead");
  await expect.poll(() => [...watched].sort()).toEqual([`track:${lead}`, `track:${vocals}`].sort());
  await agent.call("track.delete", { trackId: lead });
  await expect(choice.locator("option:checked")).toHaveText("None");
  expect(await listed()).not.toContain("Lead");
  await expect.poll(() => [...watched]).toEqual([`device:${eq}`]);
  await agent.call("edit.undo", {});
  await expect.poll(listed).toContain("Lead");
  await expect(choice.locator("option:checked")).toHaveText("None"); // it was cleared, not hidden

  // A group goes with its tracks, and the choice in it, too.
  await choice.selectOption(await choice.locator("option", { hasText: "Kick" }).getAttribute("value"));
  await expect.poll(() => watched.has(`track:${kick}`)).toBe(true);
  await agent.call("track.delete", { trackId: group.id });
  await expect(choice.locator("option:checked")).toHaveText("None");
  await expect.poll(() => [...watched]).toEqual([`device:${eq}`]);
});

test("T-166 the choice belongs to the channel: it stays while folded or away, and ends with the project", async ({
  page,
  agent,
}) => {
  const watched = watchedTargets(page);
  const { vocals, guitar, eq, device, choice } = await twoTracks(page, agent);
  const guitarEq = await addEq(agent, guitar);
  const chosen = choice.locator("option:checked");
  await choice.selectOption("Guitar");
  const both = [`track:${guitar}`, `track:${vocals}`].sort();
  await expect.poll(() => [...watched].sort()).toEqual(both);

  const fold = device.getByRole("button", { name: "Show EQ panel" });
  await fold.click();
  await expect.poll(() => watched.size).toBe(0);
  await fold.click();
  await expect(chosen).toHaveText("Guitar");
  await expect.poll(() => [...watched].sort()).toEqual(both);

  // The other channel has its own.
  await page.getByTestId(`track-header-${guitar}`).click();
  await expect(page.getByTestId(`device-${guitarEq}`)).toBeVisible();
  await expect(chosen).toHaveText("None");
  await expect.poll(() => [...watched]).toEqual([`device:${guitarEq}`]);
  await page.getByTestId(`track-header-${vocals}`).click();
  await expect(chosen).toHaveText("Guitar");

  // It is no change of the project, and stays for an A/B comparison of the mix.
  const { undoDescription } = await agent.call("edit.getHistory", {});
  expect(undoDescription).toBe("device.addEffect");
  await agent.call("project.save", { path: join(folder, "compare.vibe") });
  const { version: a } = await agent.call("version.save", { name: "A" });
  await set(agent, eq, { mid1Gain: -6 });
  const { version: b } = await agent.call("version.save", { name: "B" });
  await agent.call("version.setAB", { a: a.id, b: b.id });
  await agent.call("version.toggleAB", {});
  await expect(device.getByTestId(`parameter-${eq}-mid1Gain`)).toHaveText("+0.00 dB");
  await expect(chosen).toHaveText("Guitar");

  // Delete goes back to none.
  await choice.focus();
  await page.keyboard.press("Delete");
  await expect(chosen).toHaveText("None");
  await choice.selectOption("Guitar");

  // The same project opened again has the same ids, but is another project for every view setting.
  await agent.call("project.open", { path: join(folder, "compare.vibe") });
  await expect(device).toHaveCount(0);
  await page.getByTestId(`track-header-${vocals}`).click();
  await expect(chosen).toHaveText("None");
});

test("T-166 a group is drawn but not marked against its own track; muted and soloed tracks are named", async ({
  page,
  agent,
}) => {
  const { vocals, guitar, canvas, choice, note } = await twoTracks(page, agent);
  await agent.call("track.group", { trackIds: [vocals], name: "Voices" });
  await playLoop(agent);
  await choice.selectOption("Voices");
  await expect(note).toHaveText("No marks: Vocals is part of Voices");
  await expect.poll(async () => (await picture(canvas)).painted).toBeGreaterThan(500);
  await page.waitForTimeout(2000);
  expect(await markedBands(canvas)).toEqual([]);

  await choice.selectOption("Guitar");
  await expect(note).toHaveCount(0);
  await expect.poll(async () => (await markedBands(canvas)).length, { timeout: 10_000 }).toBe(1);
  for (const silence of [
    { method: "track.setMute", params: { trackId: guitar, muted: true }, text: "Guitar is muted" },
    { method: "track.setSolo", params: { trackId: vocals, soloed: true }, text: "Guitar is silent (solo)" },
    { method: "track.setSolo", params: { trackId: guitar, soloed: true }, text: "Vocals is silent (solo)" },
  ] as const) {
    if (silence.method === "track.setMute") await agent.call(silence.method, silence.params);
    else await agent.call(silence.method, silence.params);
    await expect(note).toHaveText(silence.text);
    await expect.poll(() => markedBands(canvas), { timeout: 10_000 }).toEqual([]); // the engine agrees
    await agent.call("edit.undo", {});
    await expect(note).toHaveCount(0);
    await expect.poll(async () => (await markedBands(canvas)).length, { timeout: 10_000 }).toBe(1);
  }
  await agent.call("transport.stop", {});
});

test("T-166 a real mix at normal and narrow width, with a long name", async ({ page, agent }) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Lead" });
  const { track: pad } = await agent.call("track.create", {
    kind: "midi",
    name: "Warm pad with a rather long name of its own",
  });
  for (const [trackId, pitches] of [
    [track.id, [60, 64, 67]],
    [pad.id, [48, 55, 60, 64]],
  ] as const) {
    await agent.call("device.addInstrument", { trackId, pluginId: "synth" });
    const { clip } = await agent.call("clip.createMidi", { trackId, start: 0, length: 4 });
    const notes = pitches.map((pitch) => ({ pitch, start: 0, length: 3.9, velocity: 100 }));
    await agent.call("notes.add", { clipId: clip.id, notes });
  }
  const eq = await addEq(agent, track.id);
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const { device, canvas, choice } = panelOf(page, eq);
  await choice.selectOption({ index: 1 });
  await device.scrollIntoViewIfNeeded(); // behind the synth's wide panel, and nothing is drawn off screen
  await playLoop(agent);
  await expect.poll(async () => (await picture(canvas)).painted).toBeGreaterThan(500);
  await page.waitForTimeout(2000);
  await screenshot(page, "eq-synths.png");
  await page.setViewportSize({ width: 900, height: 600 });
  await choice.scrollIntoViewIfNeeded();
  await page.waitForTimeout(500);
  await screenshot(page, "eq-synths-narrow.png");
  // Nothing sticks out of the device.
  const [frame, field] = [await device.boundingBox(), await choice.boundingBox()];
  if (frame === null || field === null) throw new Error("not visible");
  expect(field.x + field.width).toBeLessThanOrEqual(frame.x + frame.width);
  expect(field.y + field.height).toBeLessThanOrEqual(frame.y + frame.height);
  await agent.call("transport.stop", {});
});
