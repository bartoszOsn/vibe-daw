// Shared by the specs that edit notes in the piano roll: opening a clip, positions in the note area, drags.
import type { Locator, Page } from "@playwright/test";
import type { Note, NoteInput } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi } from "./fixtures";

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

export const editor = (page: Page): Locator => page.getByRole("group", { name: "Note editor" });
