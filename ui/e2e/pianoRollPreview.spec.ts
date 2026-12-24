// T-170: the lit key of the piano roll and hearing notes. What sounds is checked twice: by the live note
// commands the page sends, and by the level the engine measures (the transport is stopped, so nothing else plays).
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { NoteInput } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { controllableConnection, engineUrl, expect, openUi, test } from "./fixtures";

const screenshotDir = resolve(dirname(fileURLToPath(import.meta.url)), "..", "test-results");

/** Clearly sounding and clearly silent track levels (peak, dBFS). */
const SOUNDING_DB = -40;
const SILENT_DB = -70;

const key = (page: Page, pitch: number): Locator => page.getByTestId(`pianoroll-key-${String(pitch)}`);
const note = (page: Page, id: string | undefined): Locator =>
  page.locator(`[data-testid="pianoroll-note"][data-note-id="${id ?? ""}"]`);

interface Point {
  x: number;
  y: number;
}

async function centre(locator: Locator): Promise<Point> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("element has no bounding box (not rendered)");
  return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
}

const LIVE_NOTE_NAMES: Record<string, string> = {
  "track.noteOn": "on",
  "track.playNote": "play",
  "track.noteOff": "off",
};

/** A request of the page as e.g. "on 60", "play 62", "off 60"; null if it is not a live note command. */
function liveNote(request: string | Buffer): string | null {
  const { method, params } = JSON.parse(String(request)) as { method: string; params?: { pitch?: number } };
  const name = LIVE_NOTE_NAMES[method];
  return name === undefined ? null : `${name} ${String(params?.pitch)}`;
}

/** The live note commands the page sends from now on. */
function liveNotes(page: Page): string[] {
  const sent: string[] = [];
  page.on("websocket", (socket) => {
    socket.on("framesent", ({ payload }) => {
      const call = liveNote(payload);
      if (call !== null) sent.push(call);
    });
  });
  return sent;
}

const started = (sent: readonly string[]): string[] => sent.filter((call) => !call.startsWith("off"));

interface Setup {
  trackId: string;
  clipId: string;
  noteIds: readonly string[];
  sent: string[];
}

async function openClip(
  page: Page,
  agent: EngineClient,
  notes: NoteInput[],
  { instrument = true }: { instrument?: boolean } = {},
): Promise<Setup> {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  if (instrument) await agent.call("device.addInstrument", { trackId: track.id, pluginId: "synth" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start: 0, length: 8 });
  const { noteIds } =
    notes.length > 0 ? await agent.call("notes.add", { clipId: clip.id, notes }) : { noteIds: [] };
  const sent = liveNotes(page);
  await openUi(page);
  await openInPianoRoll(page, clip.id);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(notes.length);
  return { trackId: track.id, clipId: clip.id, noteIds, sent };
}

async function openInPianoRoll(page: Page, clipId: string): Promise<void> {
  await page.locator(`[data-testid="clip"][data-clip-id="${clipId}"]`).dblclick();
  await expect(page.getByTestId("pianoroll")).toHaveAttribute("data-clip-id", clipId);
  await expect(page.getByTestId("pianoroll-scroll")).toHaveAttribute("data-opened", "true");
}

async function peakDb(agent: EngineClient, trackId: string): Promise<number> {
  const { tracks } = await agent.call("mixer.getMeters", {});
  return tracks.find((meter) => meter.trackId === trackId)?.peakDb ?? -160;
}

const expectSounding = (agent: EngineClient, trackId: string): Promise<void> =>
  expect.poll(() => peakDb(agent, trackId)).toBeGreaterThan(SOUNDING_DB);
const expectSilent = (agent: EngineClient, trackId: string): Promise<void> =>
  expect.poll(() => peakDb(agent, trackId), { timeout: 10_000 }).toBeLessThan(SILENT_DB);

/** Moves the mouse in small steps to `to`, letting the page draw (and answer) between the steps. */
async function moveSlowly(page: Page, from: Point, to: Point, steps: number): Promise<void> {
  for (let step = 1; step <= steps; step++) {
    await page.mouse.move(
      from.x + ((to.x - from.x) * step) / steps,
      from.y + ((to.y - from.y) * step) / steps,
    );
    await page.waitForTimeout(40);
  }
}

test.afterEach(async ({ page }) => {
  await page.mouse.up();
});

test("T-170 AC1 hovering row C4 lights its key and shows C4", async ({ page, agent }) => {
  await openClip(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 64, start: 1, length: 2 },
    { pitch: 67, start: 3, length: 1 },
  ]);
  const lit = page.locator("[data-testid^=pianoroll-key-][data-hovered]");
  await expect(lit).toHaveCount(0);

  const grid = await centre(page.getByTestId("pianoroll-grid"));
  const c4 = await centre(key(page, 60));
  await page.mouse.move(grid.x, c4.y);
  await expect(lit).toHaveCount(1);
  await expect(lit).toHaveText("C4");
  await expect(lit).toHaveAttribute("data-pitch", "60");
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: resolve(screenshotDir, "T-170-hover-c4.png") });

  // A row whose key has no name at this zoom shows it too; so does the key itself under the mouse.
  await page.mouse.move(grid.x, (await centre(key(page, 61))).y);
  await expect(lit).toHaveText("C#4");
  await page.getByTestId("pianoroll").screenshot({ path: resolve(screenshotDir, "T-170-hover-cs4.png") });
  await page.mouse.move(c4.x, (await centre(key(page, 62))).y);
  await expect(lit).toHaveText("D4");

  // The rows scroll under a still mouse.
  const rowHeight = Number(await page.getByTestId("pianoroll-scroll").getAttribute("data-row-height"));
  await page.getByTestId("pianoroll-scroll").evaluate((element, distance) => {
    element.scrollTop += distance;
  }, rowHeight);
  await expect(lit).toHaveText("C#4");

  // Above the rows (ruler) and outside the piano roll nothing is lit.
  const ruler = await centre(page.getByTestId("pianoroll-ruler"));
  await page.mouse.move(grid.x, ruler.y);
  await expect(lit).toHaveCount(0);
  await page.mouse.move(grid.x, c4.y);
  await expect(lit).toHaveCount(1);
  await page.mouse.move(5, 5);
  await expect(lit).toHaveCount(0);
});

test("T-170 AC2 a key sounds until release, and gliding over the keys changes the note", async ({
  page,
  agent,
}) => {
  const { trackId, sent } = await openClip(page, agent, []);
  const from = await centre(key(page, 60));
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await expect(key(page, 60)).toHaveAttribute("data-pressed", "true");
  await expectSounding(agent, trackId);
  await page.getByTestId("pianoroll").screenshot({ path: resolve(screenshotDir, "T-170-pressed-key.png") });
  // Much longer than the short sound of a drawn note.
  await page.waitForTimeout(1500);
  expect(await peakDb(agent, trackId)).toBeGreaterThan(SOUNDING_DB);
  expect(sent).toEqual(["on 60"]);

  await page.mouse.move(from.x, (await centre(key(page, 61))).y, { steps: 3 });
  await expect.poll(() => sent).toEqual(["on 60", "off 60", "on 61"]);
  await page.mouse.move(from.x, (await centre(key(page, 62))).y, { steps: 3 });
  await expect.poll(() => sent).toEqual(["on 60", "off 60", "on 61", "off 61", "on 62"]);
  await expect(key(page, 62)).toHaveAttribute("data-pressed", "true");
  await expectSounding(agent, trackId);

  // Released outside the piano roll.
  await page.mouse.move(300, 5);
  await page.mouse.up();
  await expect(page.locator("[data-pressed]")).toHaveCount(0);
  await expect.poll(() => sent.at(-1)).toMatch(/^off/);
  await expectSilent(agent, trackId);
  // Playing keys changes nothing in the project.
  expect((await agent.call("edit.getHistory", {})).undoDescription).not.toContain("note");
});

test("T-170 AC2 drawing sounds once; dragging sounds once per new pitch and not for a move in time", async ({
  page,
  agent,
}) => {
  const { trackId, noteIds, sent } = await openClip(page, agent, [{ pitch: 60, start: 1, length: 1 }]);
  const c4 = await centre(note(page, noteIds[0]));
  const row = async (pitch: number): Promise<number> => (await centre(key(page, pitch))).y;

  // Selecting is silent, and so is a move in time only.
  await page.mouse.move(c4.x, c4.y);
  await page.mouse.down();
  await moveSlowly(page, c4, { x: c4.x + 150, y: c4.y }, 6);
  await page.mouse.up();
  await expect
    .poll(async () => Number(await note(page, noteIds[0]).getAttribute("data-start")))
    .toBeGreaterThan(1);
  expect(sent).toEqual([]);
  expect(await peakDb(agent, trackId)).toBeLessThan(SILENT_DB);

  // Three semitones up, back and forth in time as well: one sound per pitch.
  const from = await centre(note(page, noteIds[0]));
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  for (const pitch of [61, 62, 63]) {
    await page.mouse.move(from.x, await row(pitch), { steps: 4 });
    await expect.poll(() => started(sent).at(-1)).toBe(`play ${String(pitch)}`);
  }
  await moveSlowly(page, { x: from.x, y: await row(63) }, { x: from.x - 100, y: await row(63) }, 4);
  await expectSounding(agent, trackId);
  await page.mouse.up();
  expect(started(sent)).toEqual(["play 61", "play 62", "play 63"]);
  await expect(note(page, noteIds[0])).toHaveAttribute("data-pitch", "63");
  await expectSilent(agent, trackId);

  // Arrow keys: up sounds, right does not.
  sent.length = 0;
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("ArrowRight");
  await expect(note(page, noteIds[0])).toHaveAttribute("data-pitch", "64");
  await expect.poll(() => started(sent)).toEqual(["play 64"]);
  await expectSilent(agent, trackId);

  // A drawn note.
  sent.length = 0;
  await page.getByTestId("pianoroll-draw").click();
  await page.mouse.click(from.x + 200, await row(58));
  await expectSounding(agent, trackId);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(2);
  expect(started(sent)).toEqual(["play 58"]);
  await expectSilent(agent, trackId);
});

test("T-172 resizing, velocity drags and the clicks of a double click are silent; an added note sounds once", async ({
  page,
  agent,
}) => {
  const { trackId, noteIds, sent } = await openClip(page, agent, [{ pitch: 60, start: 2, length: 1 }]);
  const shown = note(page, noteIds[0]);
  const edge = await centre(shown.getByTestId("pianoroll-note-edge"));
  const laneY = (await centre(page.getByTestId("pianoroll-velocity-lane"))).y;
  /** Drags across several rows, or over a good part of the velocity lane. */
  const dragFrom = async (from: Point): Promise<void> => {
    await page.mouse.move(from.x, from.y);
    await page.mouse.down();
    await moveSlowly(page, from, { x: from.x - 60, y: from.y - 18 }, 5);
    await page.mouse.up();
  };
  await dragFrom(edge);
  await expect(shown).not.toHaveAttribute("data-length", "1");
  await dragFrom(await centre(shown.getByTestId("pianoroll-note-start")));
  await expect(shown).not.toHaveAttribute("data-start", "2");
  await dragFrom({ x: (await shown.boundingBox())?.x ?? 0, y: laneY });
  await expect(shown).not.toHaveAttribute("data-velocity", "100");
  await page.mouse.dblclick((await centre(shown)).x, (await centre(shown)).y);
  await expect(shown).toHaveCount(0);
  expect(sent).toEqual([]);
  expect(await peakDb(agent, trackId)).toBeLessThan(SILENT_DB);

  await page.mouse.dblclick(edge.x, (await centre(key(page, 58))).y);
  await expect(page.getByTestId("pianoroll-note")).toHaveCount(1);
  await expectSounding(agent, trackId);
  expect(sent).toEqual(["play 58"]);
  await expectSilent(agent, trackId);
});

test("T-170 AC2 of several moved notes only the dragged one sounds", async ({ page, agent }) => {
  const { noteIds, sent } = await openClip(page, agent, [
    { pitch: 60, start: 0, length: 1 },
    { pitch: 64, start: 0, length: 1 },
    { pitch: 67, start: 0, length: 1 },
  ]);
  const from = await centre(note(page, noteIds[1]));
  await page.mouse.click(from.x, from.y);
  await page.keyboard.press("Control+a");
  await page.mouse.down();
  for (const pitch of [65, 66]) {
    await page.mouse.move(from.x, (await centre(key(page, pitch))).y, { steps: 4 });
    await expect.poll(() => started(sent).at(-1)).toBe(`play ${String(pitch)}`);
  }
  await page.mouse.up();
  await expect(note(page, noteIds[0])).toHaveAttribute("data-pitch", "62");
  expect(started(sent)).toEqual(["play 65", "play 66"]);
  // With the arrow keys, the highest note of the first chord.
  await page.keyboard.press("ArrowDown");
  await expect(note(page, noteIds[0])).toHaveAttribute("data-pitch", "61");
  expect(started(sent)).toEqual(["play 65", "play 66", "play 68"]);
});

test("T-170 AC2 nothing sounds with the headphones switch off, also after a restart", async ({
  page,
  agent,
}) => {
  const { trackId, clipId, noteIds, sent } = await openClip(page, agent, [
    { pitch: 60, start: 1, length: 1 },
  ]);
  const headphones = page.getByRole("button", { name: "Hear notes" });
  await expect(headphones).toHaveAttribute("aria-pressed", "true");

  const everything = async (): Promise<void> => {
    const at = await centre(key(page, 62));
    await page.mouse.move(at.x, at.y);
    await page.mouse.down();
    await moveSlowly(page, at, await centre(key(page, 64)), 4);
    await page.waitForTimeout(300);
    expect(await peakDb(agent, trackId)).toBeLessThan(SILENT_DB);
    await page.mouse.up();
    const from = await centre(note(page, noteIds[0]));
    await page.mouse.move(from.x, from.y);
    await page.mouse.down();
    await moveSlowly(page, from, { x: from.x, y: from.y - 24 }, 4);
    await page.mouse.up();
    await page.getByTestId("pianoroll-draw").click();
    const count = await page.getByTestId("pianoroll-note").count();
    await page.mouse.click(from.x + 200, from.y);
    await expect(page.getByTestId("pianoroll-note")).toHaveCount(count + 1);
    await page.getByTestId("pianoroll-draw").click();
    await page.waitForTimeout(200);
    expect(await peakDb(agent, trackId)).toBeLessThan(SILENT_DB);
    expect(started(sent)).toEqual([]);
  };
  await headphones.click();
  await expect(headphones).toHaveAttribute("aria-pressed", "false");
  await page.getByTestId("pianoroll").screenshot({ path: resolve(screenshotDir, "T-170-switch-off.png") });
  await everything();

  await openUi(page);
  await openInPianoRoll(page, clipId);
  await expect(headphones).toHaveAttribute("aria-pressed", "false");
  await everything();

  await headphones.click();
  await key(page, 62).click();
  await expect.poll(() => started(sent)).toEqual(["on 62"]);
});

interface HeldKey {
  page: Page;
  agent: EngineClient;
  clipId: string;
  otherClipId: string;
}

// While the mouse button is down, buttons and clips are activated through the DOM.
const waysToLoseAKey: Record<string, (held: HeldKey) => Promise<unknown>> = {
  "the window loses the focus": ({ page }) => page.evaluate(() => window.dispatchEvent(new Event("blur"))),
  "the pointer is lost": async ({ page }) => {
    // The browser starts the capture with the event after the press, and reports the loss with the next one.
    const at = await centre(key(page, 60));
    await page.mouse.move(at.x + 1, at.y);
    await page.getByTestId("pianoroll-keys").evaluate((element) => {
      for (let id = 0; id < 100; id++) if (element.hasPointerCapture(id)) element.releasePointerCapture(id);
    });
    await page.mouse.move(400, 200);
  },
  "the button is released while another one is down": async ({ page }) => {
    await page.mouse.down({ button: "right" });
    await page.mouse.up({ button: "left" });
    await page.mouse.up({ button: "right" });
  },
  "the piano roll is closed": ({ page }) =>
    page.getByRole("button", { name: "Close clip" }).evaluate((element: HTMLElement) => element.click()),
  "the headphones switch is turned off": ({ page }) =>
    page.getByRole("button", { name: "Hear notes" }).evaluate((element: HTMLElement) => element.click()),
  "another clip is opened": ({ page, otherClipId }) =>
    page.locator(`[data-testid="clip"][data-clip-id="${otherClipId}"]`).dispatchEvent("dblclick"),
  "the clip is deleted": ({ agent, clipId }) => agent.call("clip.delete", { clipId }),
};

for (const [way, end] of Object.entries(waysToLoseAKey)) {
  test(`T-170 AC2 a held key ends when ${way}`, async ({ page, agent }) => {
    const { trackId, clipId, sent } = await openClip(page, agent, []);
    const { clip: other } = await agent.call("clip.createMidi", { trackId, start: 8, length: 4 });
    await expect(page.getByTestId("clip")).toHaveCount(2);
    const at = await centre(key(page, 60));
    await page.mouse.move(at.x, at.y);
    await page.mouse.down();
    await expectSounding(agent, trackId);
    expect(sent).toEqual(["on 60"]);
    await end({ page, agent, clipId, otherClipId: other.id });
    await expect.poll(() => sent).toEqual(["on 60", "off 60"]);
    await expectSilent(agent, trackId);
  });
}

test("T-170 a track without an instrument stays quiet without an error", async ({ page, agent }) => {
  const { noteIds, sent } = await openClip(page, agent, [{ pitch: 60, start: 1, length: 1 }], {
    instrument: false,
  });
  const at = await centre(key(page, 62));
  await page.mouse.move(at.x, at.y);
  await page.mouse.down();
  await moveSlowly(page, at, await centre(key(page, 64)), 4);
  await page.mouse.up();
  await note(page, noteIds[0]).click();
  await page.keyboard.press("ArrowUp");
  await expect(note(page, noteIds[0])).toHaveAttribute("data-pitch", "61");
  await page.waitForTimeout(200);
  expect(started(sent)).toContain("play 61");
  await expect(page.getByRole("alert")).toHaveCount(0);
});

test("T-170 the sound follows a fast mouse although the engine answers late", async ({ page, agent }) => {
  // Every answer to a pressed key takes 150 ms. (A routed socket reports no frames, so the calls are noted here.)
  const sent: string[] = [];
  await page.routeWebSocket(engineUrl(), (socket) => {
    const server = socket.connectToServer();
    const late = new Set<unknown>();
    socket.onMessage((message) => {
      const { id, method } = JSON.parse(String(message)) as { id: unknown; method: string };
      const call = liveNote(message);
      if (call !== null) sent.push(call);
      if (method === "track.noteOn") late.add(id);
      server.send(message);
    });
    server.onMessage((message) => {
      const { id } = JSON.parse(String(message)) as { id?: unknown };
      if (id !== undefined && late.delete(id)) setTimeout(() => socket.send(message), 150);
      else socket.send(message);
    });
  });
  await openClip(page, agent, []);
  const from = await centre(key(page, 64));
  const to = await centre(key(page, 56));
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  for (let sweep = 0; sweep < 5; sweep++) {
    await page.mouse.move(to.x, to.y, { steps: 10 });
    await page.mouse.move(from.x, from.y, { steps: 10 });
  }
  await page.mouse.move(to.x, to.y, { steps: 10 });
  await expect.poll(() => started(sent).at(-1), { timeout: 1000 }).toBe("on 56");
  // About 90 keys were crossed; the ones that could not keep up are left out, not played late.
  expect(started(sent).length).toBeLessThan(40);
  await page.mouse.up();
  await expect.poll(() => sent.at(-1)).toBe("off 56");
});

test("T-172 a connection lost while a key is held leaves no sound, also after the reconnect", async ({
  page,
  agent,
}) => {
  const connection = await controllableConnection(page);
  const { trackId } = await openClip(page, agent, []);
  const at = await centre(key(page, 60));
  await page.mouse.move(at.x, at.y);
  await page.mouse.down();
  await expectSounding(agent, trackId);
  connection.setOffline(true);
  await expectSilent(agent, trackId);
  await page.mouse.up();
  connection.setOffline(false);
  await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Connected");
  await page.waitForTimeout(500);
  expect(await peakDb(agent, trackId)).toBeLessThan(SILENT_DB);

  // The next key plays and ends as usual.
  await page.mouse.down();
  await expectSounding(agent, trackId);
  await page.mouse.up();
  await expectSilent(agent, trackId);
});

test("T-172 a screen reader gets the keyboard as one named group without loose key names", async ({
  page,
  agent,
}) => {
  await openClip(page, agent, []);
  await expect(page.getByTestId("pianoroll-keys")).toMatchAriaSnapshot(`- group "Piano keyboard"`);
  expect(await page.getByTestId("pianoroll-keys").ariaSnapshot()).toBe('- group "Piano keyboard"');
});
