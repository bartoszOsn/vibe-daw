// Shared by the specs that edit notes in the piano roll: opening a clip, positions in the note area, drags.
import { copyFileSync, mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { Note, NoteInput } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi } from "./fixtures";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");

/** A picture of the piano roll in test-results; with VIBE_UPDATE_SCREENSHOTS=1 also in the task's report folder. */
export async function saveScreenshot(page: Page, task: string, name: string): Promise<void> {
  const path = resolve(uiDir, "test-results", `${task}-${name}.png`);
  await page.getByTestId("pianoroll").screenshot({ path });
  if (process.env.VIBE_UPDATE_SCREENSHOTS !== "1") return;
  const reportDir = resolve(uiDir, "../docs/reports", task);
  mkdirSync(reportDir, { recursive: true });
  copyFileSync(path, resolve(reportDir, `${name}.png`));
}

export interface Box {
  x: number;
  y: number;
  width: number;
  height: number;
}

export async function boxOf(locator: Locator): Promise<Box> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("element has no bounding box (not rendered)");
  return box;
}

export const arrangementClip = (page: Page, clipId: string): Locator =>
  page.locator(`[data-testid="clip"][data-clip-id="${clipId}"]`);
export const pianoNote = (page: Page, noteId: string): Locator =>
  page.locator(`[data-testid="pianoroll-note"][data-note-id="${noteId}"]`);

export interface Setup {
  clipId: string;
  clipStart: number;
  noteIds: readonly string[];
}

/** A MIDI track with one clip (`length` beats at `start`) holding `notes`, opened in the piano roll. */
export async function openClipWithNotes(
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

export interface Geometry {
  grid: Box;
  pixelsPerBeat: number;
  rowHeight: number;
  rangeStart: number;
  snapStep: number;
}

export async function geometry(page: Page): Promise<Geometry> {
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
export function pointAt(g: Geometry, songBeat: number, pitch: number): { x: number; y: number } {
  return {
    x: g.grid.x + (songBeat - g.rangeStart) * g.pixelsPerBeat,
    y: g.grid.y + (127 - pitch + 0.5) * g.rowHeight,
  };
}

export async function drag(
  page: Page,
  from: { x: number; y: number },
  to: { x: number; y: number },
): Promise<void> {
  await page.mouse.move(from.x, from.y);
  await page.mouse.down();
  await page.mouse.move(to.x, to.y, { steps: 8 });
  await page.mouse.up();
}

export async function listNotes(agent: EngineClient, clipId: string): Promise<readonly Note[]> {
  return (await agent.call("notes.list", { clipId })).notes;
}

/** Notes reduced to the fields an edit changes, sorted like notes.list. */
export function shape(notes: readonly Note[]): Omit<Note, "muted">[] {
  return notes.map(({ id, pitch, start, length, velocity }) => ({ id, pitch, start, length, velocity }));
}

export type Span = [pitch: number, start: number, length: number];

export const spans = async (agent: EngineClient, clipId: string): Promise<Span[]> =>
  (await listNotes(agent, clipId)).map(({ pitch, start, length }) => [pitch, start, length]);
export const expectSpans = (agent: EngineClient, clipId: string, expected: Span[]): Promise<void> =>
  expect.poll(() => spans(agent, clipId)).toEqual(expected);
export const selectedIds = (page: Page): Promise<(string | null)[]> =>
  page
    .locator('[data-testid="pianoroll-note"][data-selected="true"]')
    .evaluateAll((notes) => notes.map((note) => note.getAttribute("data-note-id")));
/** Number of undo steps, counted by undoing all of them and doing them again. */
export async function undoSteps(agent: EngineClient): Promise<number> {
  let steps = 0;
  while ((await agent.call("edit.getHistory", {})).canUndo) {
    await agent.call("edit.undo", {});
    steps += 1;
  }
  for (let step = 0; step < steps; step++) await agent.call("edit.redo", {});
  return steps;
}

export const editor = (page: Page): Locator => page.getByRole("group", { name: "Note editor" });

export interface HeldMessages {
  /** From now on nothing from the engine reaches the page's code; what the page sends still goes out. */
  hold(): Promise<void>;
  /** The held messages in the order they arrived: "answer to notes.add", "project.changed" and so on. */
  held(): Promise<string[]>;
  /**
   * Delivers the first `count` held messages, or all and ends the holding. The page draws only after the last
   * of them, as it does when messages arrive faster than it can draw.
   */
  release(count?: number): Promise<void>;
}

/** Lets a test decide when the page gets the engine's messages. Must be called before the UI is opened. */
export async function holdableMessages(page: Page): Promise<HeldMessages> {
  interface HoldingWindow {
    heldMessages: { holding: boolean; queue: { socket: WebSocket; data: string; name: string }[] };
  }
  await page.addInitScript(() => {
    const state: HoldingWindow["heldMessages"] = { holding: false, queue: [] };
    (window as unknown as HoldingWindow).heldMessages = state;
    window.WebSocket = class extends WebSocket {
      private readonly methods = new Map<unknown, string>();

      constructor(url: string | URL, protocols?: string | string[]) {
        super(url, protocols);
        // The first listener of the socket, so it can keep a message from the others. Released messages
        // are not trusted events.
        this.addEventListener("message", (event) => {
          if (!event.isTrusted || !state.holding) return;
          event.stopImmediatePropagation();
          const data = String(event.data);
          const { id, method } = JSON.parse(data) as { id?: number; method?: string };
          const name = method ?? `answer to ${this.methods.get(id) ?? "nothing"}`;
          state.queue.push({ socket: this, data, name });
        });
      }

      override send(data: string): void {
        const { id, method } = JSON.parse(data) as { id?: number; method: string };
        this.methods.set(id, method);
        super.send(data);
      }
    };
  });
  return {
    hold: () =>
      page.evaluate(() => {
        (window as unknown as HoldingWindow).heldMessages.holding = true;
      }),
    held: () =>
      page.evaluate(() => (window as unknown as HoldingWindow).heldMessages.queue.map(({ name }) => name)),
    release: (count) =>
      page.evaluate(async (count) => {
        const state = (window as unknown as HoldingWindow).heldMessages;
        for (const { socket, data } of state.queue.splice(0, count ?? state.queue.length)) {
          socket.dispatchEvent(new MessageEvent("message", { data }));
          // Promise callbacks run between two messages, as in the browser; drawing does not.
          for (let turn = 0; turn < 20; turn++) await Promise.resolve();
        }
        if (count === undefined) state.holding = false;
      }, count),
  };
}
