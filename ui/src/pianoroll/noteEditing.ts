// Pure helpers for piano roll editing (T-031): grid snapping, group moves and resizes that stay valid for
// notes.update, and the velocity lane's value <-> pixel mapping. Times are beats relative to the clip start
// unless a name says "song"; grid lines are on the song timeline (as notes.quantize, ADR-032).
import type { Note, NoteUpdate } from "@vibe-daw/schema";
import { TOP_PITCH } from "./pianoRollMath";

/** Rounds beats to 1e-9 like the engine (model::roundBeats), so snapped values carry no float noise. */
export function roundBeats(beats: number): number {
  const rounded = Math.round(beats * 1e9) / 1e9;
  return rounded === 0 ? 0 : rounded;
}

/** Nearest grid line (multiple of `step`) to a song beat. */
export function snapNearest(songBeat: number, step: number): number {
  return roundBeats(Math.round(songBeat / step + 1e-9) * step);
}

/** Grid line at or before a song beat (the grid cell a click falls into). */
export function snapFloor(songBeat: number, step: number): number {
  return roundBeats(Math.floor(songBeat / step + 1e-9) * step);
}

/** Changes to apply to every selected note during a move or resize. */
export interface NoteDelta {
  beats: number;
  semitones: number;
}

/**
 * Limits a move of `notes` so every note keeps a valid start (0 <= start < clipLength) and pitch (0..127).
 * A time delta that would leave the clip is reduced by whole grid steps (keeping the notes on their grid
 * offset); if that is not possible the notes do not move in time.
 */
export function clampMove(
  notes: readonly Note[],
  delta: NoteDelta,
  clipLength: number,
  step: number,
): NoteDelta {
  if (notes.length === 0) return { beats: 0, semitones: 0 };
  let minStart = Infinity;
  let maxStart = -Infinity;
  let minPitch = TOP_PITCH;
  let maxPitch = 0;
  for (const note of notes) {
    minStart = Math.min(minStart, note.start);
    maxStart = Math.max(maxStart, note.start);
    minPitch = Math.min(minPitch, note.pitch);
    maxPitch = Math.max(maxPitch, note.pitch);
  }
  let beats = delta.beats;
  const fits = (value: number): boolean => minStart + value >= -1e-9 && maxStart + value < clipLength - 1e-9;
  if (minStart + beats < -1e-9) beats += Math.ceil((-(minStart + beats) - 1e-9) / step) * step;
  if (maxStart + beats >= clipLength - 1e-9) {
    beats -= Math.ceil((maxStart + beats - clipLength + 1e-9) / step) * step;
  }
  if (!fits(beats)) beats = 0;
  const semitones = Math.min(TOP_PITCH - maxPitch, Math.max(-minPitch, delta.semitones));
  return { beats: roundBeats(beats), semitones };
}

/** notes.update entries for moving `notes` by an already clamped delta (empty if nothing moves). */
export function moveUpdates(notes: readonly Note[], delta: NoteDelta): NoteUpdate[] {
  if (delta.beats === 0 && delta.semitones === 0) return [];
  return notes.map((note) => ({
    id: note.id,
    start: Math.max(0, roundBeats(note.start + delta.beats)),
    pitch: note.pitch + delta.semitones,
  }));
}

/**
 * New lengths after dragging the right edge by `deltaBeats`: every note's length changes by the same amount
 * but never drops below `minLength` (one grid step). Notes whose length does not change are left out.
 */
export function resizeUpdates(notes: readonly Note[], deltaBeats: number, minLength: number): NoteUpdate[] {
  const updates: NoteUpdate[] = [];
  for (const note of notes) {
    const length = roundBeats(Math.max(Math.min(minLength, note.length), note.length + deltaBeats));
    if (length !== note.length) updates.push({ id: note.id, length });
  }
  return updates;
}

/** Applies notes.update-style changes to notes (for the preview shown while dragging). */
export function applyUpdates(notes: readonly Note[], updates: readonly NoteUpdate[]): Note[] {
  if (updates.length === 0) return [...notes];
  const byId = new Map(updates.map((update) => [update.id, update]));
  return notes.map((note) => {
    const update = byId.get(note.id);
    return update === undefined ? note : { ...note, ...update };
  });
}

export const VELOCITY_MIN = 1;
export const VELOCITY_MAX = 127;

/** Velocity under a point `y` px below the top of a lane `height` px tall: 127 at the top, 1 at the bottom. */
export function velocityAt(y: number, height: number): number {
  if (height <= 0) return VELOCITY_MAX;
  const value = Math.round(VELOCITY_MAX * (1 - y / height));
  return Math.min(VELOCITY_MAX, Math.max(VELOCITY_MIN, value));
}

/** Height in px of a velocity bar in a lane `height` px tall (the inverse of velocityAt). */
export function velocityBarHeight(velocity: number, height: number): number {
  return (velocity / VELOCITY_MAX) * height;
}

/** Notes whose start is inside the beat range and whose pitch is inside the pitch range (box selection). */
export function notesInBox(
  notes: readonly Note[],
  box: { startBeat: number; endBeat: number; lowPitch: number; highPitch: number },
): string[] {
  return notes
    .filter(
      (note) =>
        note.pitch >= box.lowPitch &&
        note.pitch <= box.highPitch &&
        note.start < box.endBeat &&
        note.start + note.length > box.startBeat,
    )
    .map((note) => note.id);
}

/**
 * A drag in progress, kept as a change relative to the dragged notes (by id) rather than as absolute values,
 * so the preview and the command sent on release always start from the latest engine notes: an agent's edit
 * of the same notes during the drag is kept, and notes deleted meanwhile drop out of the edit.
 */
export type DragEdit =
  | { kind: "move"; ids: ReadonlySet<string>; delta: NoteDelta }
  | { kind: "resize"; ids: ReadonlySet<string>; deltaBeats: number }
  | { kind: "velocity"; ids: ReadonlySet<string>; velocity: number };

/** True if two drag edits change the same notes in the same way (a pointer move that changes nothing). */
export function sameDragEdit(a: DragEdit | null, b: DragEdit | null): boolean {
  if (a === null || b === null) return a === b;
  if (a.kind !== b.kind || a.ids !== b.ids) return false;
  if (a.kind === "move" && b.kind === "move") {
    return a.delta.beats === b.delta.beats && a.delta.semitones === b.delta.semitones;
  }
  if (a.kind === "resize" && b.kind === "resize") return a.deltaBeats === b.deltaBeats;
  if (a.kind === "velocity" && b.kind === "velocity") return a.velocity === b.velocity;
  return false;
}

/**
 * notes.update entries for a drag applied to `notes` (the latest engine notes plus pending edits). Moves are
 * clamped to the clip again, resizes keep the one-grid-step minimum, and only notes that change are listed.
 */
export function dragUpdates(
  edit: DragEdit,
  notes: readonly Note[],
  clipLength: number,
  step: number,
): NoteUpdate[] {
  const targets = notes.filter((note) => edit.ids.has(note.id));
  switch (edit.kind) {
    case "move":
      return moveUpdates(targets, clampMove(targets, edit.delta, clipLength, step));
    case "resize":
      return resizeUpdates(targets, edit.deltaBeats, step);
    case "velocity":
      return targets
        .filter((note) => note.velocity !== edit.velocity)
        .map((note) => ({ id: note.id, velocity: edit.velocity }));
  }
}

/** True if two id sets hold the same ids. */
export function sameIds(a: ReadonlySet<string>, b: ReadonlySet<string>): boolean {
  if (a.size !== b.size) return false;
  for (const id of a) if (!b.has(id)) return false;
  return true;
}
