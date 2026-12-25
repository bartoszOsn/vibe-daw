// Pure helpers for piano roll editing (T-031): grid snapping, group moves and resizes that stay valid for
// notes.update, and the velocity lane's value <-> pixel mapping. Times are content beats (noteRange.ts) unless a name
// says "song"; grid lines are on the song timeline (as notes.quantize, ADR-032).
import type { Note, NoteInput, NoteUpdate } from "@vibe-daw/schema";
import type { ClipSpan } from "../arrangement/clipLoop";
import { BEAT_TOLERANCE, type NotesRange, contentOrigin, notesRange } from "./noteRange";
import { TOP_PITCH } from "./pianoRollMath";

/** Grid step in beats, or null while snapping is switched off (Alt). */
export type GridStep = number | null;

/** Shortest note that can be made with snapping switched off, in beats (a 1/128 note). */
export const MIN_FREE_LENGTH = 1 / 32;

/** Shortest note a drag can make: one grid step. */
export function minNoteLength(step: GridStep): number {
  return step ?? MIN_FREE_LENGTH;
}

/** Rounds beats to 1e-9 like the engine (model::roundBeats), so snapped values carry no float noise. */
export function roundBeats(beats: number): number {
  const rounded = Math.round(beats * 1e9) / 1e9;
  return rounded === 0 ? 0 : rounded;
}

/** Every grid line of the piano roll is a multiple of 1/96 beat (1/32 notes are 12, 1/32 triplets 8 of them). */
const LINES_PER_BEAT = 96;

/**
 * A song beat without the rounding errors that add up when a note is moved by 1/3 beat many times: beats next to
 * a possible grid line are put on it.
 */
function exactBeat(songBeat: number): number {
  const line = Math.round(songBeat * LINES_PER_BEAT) / LINES_PER_BEAT;
  return roundBeats(Math.abs(songBeat - line) < BEAT_TOLERANCE ? line : songBeat);
}

/**
 * Start and length with exact beats. The length comes from the exact end, so with
 * triplets a note never overlaps the next one by a rounding error.
 */
export function placeNote(start: number, length: number, clip: ClipSpan): { start: number; length: number } {
  const origin = contentOrigin(clip);
  const from = exactBeat(origin + start);
  const exactLength = roundBeats(exactBeat(origin + start + length) - from);
  const first = notesRange(clip).start;
  const placed = roundBeats(from - origin);
  return {
    start: Math.max(0, Math.abs(placed - first) < BEAT_TOLERANCE ? first : placed),
    length: exactLength > 0 ? exactLength : length,
  };
}

/**
 * placeNote for a note that is drawn. In a looped clip it ends at the loop end at the latest: the rest would never be
 * heard.
 */
export function placeNewNote(
  start: number,
  length: number,
  clip: ClipSpan,
): { start: number; length: number } {
  const placed = placeNote(start, length, clip);
  if (clip.loop === undefined) return placed;
  const room = Math.max(MIN_FREE_LENGTH, roundBeats(notesRange(clip).end - placed.start));
  return { start: placed.start, length: Math.min(placed.length, room) };
}

/** True for notes that lie exactly on top of each other. */
export function isSameNote(a: NoteInput, b: NoteInput): boolean {
  return a.pitch === b.pitch && a.start === b.start && a.length === b.length;
}

/** Nearest grid line (multiple of `step`) to a song beat. */
export function snapNearest(songBeat: number, step: number): number {
  return roundBeats(Math.round(songBeat / step + 1e-9) * step);
}

/** Grid line at or before a song beat (the grid cell a click falls into). */
export function snapFloor(songBeat: number, step: number): number {
  return roundBeats(Math.floor(songBeat / step + 1e-9) * step);
}

/**
 * Distance in beats from `beat` to where a drag by `rawBeats` puts it: on the nearest grid line, or exactly
 * under the pointer when `step` is null (Alt). Both beats are song beats.
 */
export function snapDrag(beat: number, rawBeats: number, step: GridStep): number {
  return roundBeats(step === null ? rawBeats : snapNearest(beat + rawBeats, step) - beat);
}

/**
 * snapDrag for the start of a moved note, which never goes against the pointer: a note off the grid stays where it is
 * until the pointer is nearer to the next line in its direction, and does not move in time when dragged up or down.
 */
export function snapMove(beat: number, rawBeats: number, step: GridStep): number {
  return inDirection(snapDrag(beat, rawBeats, step), rawBeats);
}

/** `beats`, or 0 if that goes against `wanted` or `wanted` is 0. */
function inDirection(beats: number, wanted: number): number {
  return Math.sign(beats) === Math.sign(wanted) ? beats : 0;
}

/** Changes to apply to every selected note during a move or resize. */
export interface NoteDelta {
  beats: number;
  semitones: number;
}

/**
 * Limits a move of `notes` so every note keeps a valid start (inside `range`, see notesRange) and pitch (0..127).
 * A time delta that would leave this range is reduced by whole grid steps (keeping the notes on their grid
 * offset), or without a grid (`step` null) to exactly the start of the range or just before its end; if
 * that is not possible the notes do not move in time. They never move against the delta: with a note after the end a
 * move to the left takes all of them back inside, with one before the start a move to the right, and any other move
 * leaves their starts as they are.
 */
export function clampMove(
  notes: readonly Note[],
  delta: NoteDelta,
  range: NotesRange,
  step: GridStep,
): NoteDelta {
  const { start, end } = range;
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
  const fits = (value: number): boolean =>
    minStart + value >= start - BEAT_TOLERANCE && maxStart + value < end - BEAT_TOLERANCE;
  if (beats === 0) {
    // Only the pitch changes.
  } else if (step === null) {
    beats = Math.max(start - minStart, Math.min(beats, end - MIN_FREE_LENGTH - maxStart));
  } else {
    if (minStart + beats < start - BEAT_TOLERANCE) {
      beats += Math.ceil((start - (minStart + beats) - BEAT_TOLERANCE) / step) * step;
    }
    if (maxStart + beats >= end - BEAT_TOLERANCE) {
      beats -= Math.ceil((maxStart + beats - end + BEAT_TOLERANCE) / step) * step;
    }
  }
  beats = fits(beats) ? inDirection(beats, delta.beats) : 0;
  const semitones = Math.min(TOP_PITCH - maxPitch, Math.max(-minPitch, delta.semitones));
  return { beats: roundBeats(beats), semitones };
}

/** notes.update entries for moving `notes` by an already clamped delta (empty if nothing moves). */
export function moveUpdates(notes: readonly Note[], delta: NoteDelta, clip: ClipSpan): NoteUpdate[] {
  if (delta.beats === 0 && delta.semitones === 0) return [];
  return notes.map((note) => {
    const pitch = note.pitch + delta.semitones;
    // Without the start, which the engine refuses for a note after the clip or loop end.
    if (delta.beats === 0) return { id: note.id, pitch };
    const { start, length } = placeNote(note.start + delta.beats, note.length, clip);
    // A triplet's length can change in the last digit.
    return { id: note.id, start, pitch, ...(length === roundBeats(note.length) ? {} : { length }) };
  });
}

/**
 * New lengths after dragging the right edge by `deltaBeats`: every note's length changes by the same amount
 * but never drops below `minLength`. In a looped clip a note does not grow past the loop end, where nobody would hear
 * it. Notes whose length does not change are left out.
 */
export function resizeUpdates(
  notes: readonly Note[],
  deltaBeats: number,
  minLength: number,
  clip: ClipSpan,
): NoteUpdate[] {
  const updates: NoteUpdate[] = [];
  const end = clip.loop === undefined ? Infinity : notesRange(clip).end;
  for (const note of notes) {
    const longest = Math.max(note.length, end - note.start);
    const wanted = Math.min(longest, Math.max(Math.min(minLength, note.length), note.length + deltaBeats));
    if (wanted === note.length) continue;
    const { length } = placeNote(note.start, wanted, clip);
    if (length !== note.length) updates.push({ id: note.id, length });
  }
  return updates;
}

/**
 * New starts and lengths after dragging the left edge by `deltaBeats`: every note keeps its end. A note cannot
 * get shorter than the shortest length for `step` (or than it already is), nor start outside `range`
 * (notesRange). A note that already starts outside stays as it is unless it gets inside.
 */
export function resizeStartUpdates(
  notes: readonly Note[],
  deltaBeats: number,
  range: NotesRange,
  step: GridStep,
): NoteUpdate[] {
  const { start: first, end } = range;
  const updates: NoteUpdate[] = [];
  const outside = (start: number): boolean => start >= end - 1e-9;
  for (const note of notes) {
    const noteEnd = note.start + note.length;
    const latest = noteEnd - Math.min(minNoteLength(step), note.length);
    let start = Math.min(latest, note.start + deltaBeats);
    if (start < first) {
      if (note.start < first) continue;
      start = first;
    }
    if (outside(start)) {
      if (outside(note.start)) continue;
      start = step === null ? end - MIN_FREE_LENGTH : start - Math.ceil((start - end + 1e-9) / step) * step;
      start = Math.max(start, note.start);
    }
    start = roundBeats(start);
    if (start !== note.start) updates.push({ id: note.id, start, length: roundBeats(noteEnd - start) });
  }
  return updates;
}

/** The part of a drawn note that stays: the grid cell of the press, or only its position without a grid. */
export interface DrawAnchor {
  start: number;
  end: number;
}

/**
 * The note between the anchor and the pointer. The anchor's start stays
 * when the pointer is to the right of it, the anchor's end when it is to the left. Never before the range
 * of the notes and never shorter than the shortest length for `step`.
 */
export function drawnSpan(
  anchor: DrawAnchor,
  pointerBeat: number,
  clip: ClipSpan,
  step: GridStep,
): { start: number; length: number } {
  const shortest = minNoteLength(step);
  const origin = contentOrigin(clip);
  const snapped =
    step === null ? roundBeats(pointerBeat) : roundBeats(snapNearest(origin + pointerBeat, step) - origin);
  const start = Math.max(notesRange(clip).start, snapped);
  if (pointerBeat < anchor.start && start <= anchor.end - shortest + 1e-9) {
    return { start, length: roundBeats(anchor.end - start) };
  }
  return { start: anchor.start, length: roundBeats(Math.max(shortest, snapped - anchor.start)) };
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
 * of the same notes during the drag is kept, and notes deleted meanwhile drop out of the edit. `step` is the
 * grid the drag snapped to; "copy" leaves the notes and adds moved copies (T-173), "resize" moves the ends of the
 * notes, "resizeStart" their starts.
 */
export type DragEdit =
  | { kind: "move" | "copy"; ids: ReadonlySet<string>; delta: NoteDelta; step: GridStep }
  | { kind: "resize" | "resizeStart"; ids: ReadonlySet<string>; deltaBeats: number; step: GridStep }
  | { kind: "velocity"; ids: ReadonlySet<string>; velocity: number };

/** True if two drag edits change the same notes in the same way (a pointer move that changes nothing). */
export function sameDragEdit(a: DragEdit | null, b: DragEdit | null): boolean {
  if (a === null || b === null) return a === b;
  if (a.kind !== b.kind || a.ids !== b.ids) return false;
  if (a.kind === "velocity" || b.kind === "velocity") {
    return a.kind === "velocity" && b.kind === "velocity" && a.velocity === b.velocity;
  }
  if (a.step !== b.step) return false;
  if ("delta" in a || "delta" in b) {
    return (
      "delta" in a &&
      "delta" in b &&
      a.delta.beats === b.delta.beats &&
      a.delta.semitones === b.delta.semitones
    );
  }
  return a.deltaBeats === b.deltaBeats;
}

/**
 * notes.update entries for a drag applied to `notes` (the latest engine notes plus pending edits). Moves are
 * clamped to the range of the notes again, resizes keep the shortest length, and only notes that change are listed.
 */
export function dragUpdates(edit: DragEdit, notes: readonly Note[], clip: ClipSpan): NoteUpdate[] {
  const targets = notes.filter((note) => edit.ids.has(note.id));
  switch (edit.kind) {
    case "move":
      return moveUpdates(targets, clampMove(targets, edit.delta, notesRange(clip), edit.step), clip);
    case "copy":
      return [];
    case "resize":
      return resizeUpdates(targets, edit.deltaBeats, minNoteLength(edit.step), clip);
    case "resizeStart":
      return resizeStartUpdates(targets, edit.deltaBeats, notesRange(clip), edit.step);
    case "velocity":
      return targets
        .filter((note) => note.velocity !== edit.velocity)
        .map((note) => ({ id: note.id, velocity: edit.velocity }));
  }
}

/**
 * The new notes of a "copy" drag: as far as a move would go, and none where the notes already are. Notes after the
 * clip or loop end that would stay there are left out.
 */
export function dragCopies(edit: DragEdit, notes: readonly Note[], clip: ClipSpan): NoteInput[] {
  if (edit.kind !== "copy") return [];
  const range = notesRange(clip);
  const targets = notes.filter((note) => edit.ids.has(note.id));
  const { beats, semitones } = clampMove(targets, edit.delta, range, edit.step);
  if (beats === 0 && semitones === 0) return [];
  return targets
    .map((note) => ({
      ...copyOfNote(note),
      ...placeNote(note.start + beats, note.length, clip),
      pitch: note.pitch + semitones,
    }))
    .filter((note) => note.start < range.end);
}

/** A new note like `note`, with its velocity and mute. */
export function copyOfNote({ pitch, start, length, velocity, muted }: Note): NoteInput {
  return { pitch, start, length, velocity, ...(muted ? { muted } : {}) };
}

/** True if two id sets hold the same ids. */
export function sameIds(a: ReadonlySet<string>, b: ReadonlySet<string>): boolean {
  if (a.size !== b.size) return false;
  for (const id of a) if (!b.has(id)) return false;
  return true;
}
