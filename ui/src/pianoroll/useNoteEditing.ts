// Note editing in the piano roll (T-031): selection (view state), draw mode, pointer gestures, the velocity
// lane and keyboard shortcuts. Every change is one notes.* command per gesture, so each gesture is exactly
// one undo step (ADR-032): a drag shows a local preview and sends a single notes.update on release.
//
// Sent notes.update edits stay in a pending list and are re-applied on top of every notes.list reply until a
// reply arrives whose request was sent after the edit's command completed (editSequence.ts); only then does
// the engine's state contain the edit for sure. So consecutive edits (fast arrow keys, a drag right after a
// key press) always start from the confirmed notes plus the edits still in flight, and the notes never jump
// back. A failed command drops its pending edit. A drag is kept as a change relative to the dragged notes
// (DragEdit) and applied to the latest notes, for the preview and for the command sent on release.
import type { Clip, Note, NoteUpdate } from "@vibe-daw/schema";
import {
  type KeyboardEvent as ReactKeyboardEvent,
  type PointerEvent as ReactPointerEvent,
  type RefObject,
  useCallback,
  useEffect,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
} from "react";
import type { EngineClient } from "../engine/rpcClient";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import { nextEditSequence } from "./editSequence";
import {
  type DragEdit,
  applyUpdates,
  clampMove,
  dragUpdates,
  moveUpdates,
  notesInBox,
  roundBeats,
  sameDragEdit,
  sameIds,
  snapFloor,
  snapNearest,
  velocityAt,
} from "./noteEditing";
import { TOP_PITCH } from "./pianoRollMath";

/** Pointer movement (px) below which a press counts as a click, not a drag. */
const DRAG_THRESHOLD_PX = 3;
/** Horizontal distance (px) within which a velocity lane press grabs a note's velocity bar. */
const VELOCITY_HIT_PX = 5;
/** Velocity of notes drawn with the mouse. */
const DRAWN_VELOCITY = 100;

export type EditMode = "select" | "draw";

/** Rubber band of a box selection in note-area px. */
export interface SelectionBox {
  left: number;
  top: number;
  width: number;
  height: number;
}

/** A sent notes.update that the shown notes may not contain yet. */
interface PendingEdit {
  key: number;
  updates: NoteUpdate[];
  /** Edit sequence number taken when the command completed; null while it is in flight. */
  resolvedAt: number | null;
}

/** Pointer state shared by every gesture; the latest position is processed once per animation frame. */
interface PointerTrack {
  pointerId: number;
  /** Element the gesture started on (pointer captured); positions are relative to it. */
  element: HTMLElement;
  clientX: number;
  clientY: number;
}

type Gesture =
  | (PointerTrack & {
      kind: "move" | "resize";
      x0: number;
      y0: number;
      dragging: boolean;
      /** The pressed note as shown at the press; the grid snaps its start (move) or end (resize). */
      anchor: Note;
      ids: ReadonlySet<string>;
      /** Note to select alone (or to drop from the selection) if the press ends without a drag. */
      clickSelect: { id: string; toggle: boolean } | null;
      edit: DragEdit | null;
    })
  | (PointerTrack & {
      kind: "box";
      x0: number;
      y0: number;
      dragging: boolean;
      base: ReadonlySet<string>;
    })
  | (PointerTrack & {
      kind: "velocity";
      edit: Extract<DragEdit, { kind: "velocity" }>;
    });

export interface NoteEditingInput {
  client: EngineClient;
  clip: Clip;
  /** The clip's notes from notes.list (null while loading). */
  notes: readonly Note[] | null;
  /** Edit sequence number taken when the request for `notes` was sent (useOpenClipNotes). */
  notesRequestedAt: number;
  /** Grid step in beats used for drawing, snapping, arrow keys and quantize. */
  snapStep: number;
  pixelsPerBeat: number;
  rowHeight: number;
  /** First shown song beat (left edge of the note area). */
  rangeStart: number;
  onError: (message: string) => void;
  /** The focusable note editor; a press in the note area or velocity lane focuses it for the shortcuts. */
  editorRef: RefObject<HTMLElement | null>;
}

export interface NoteEditing {
  /** Notes to show: the engine's notes with the pending edits and the current drag applied. */
  displayNotes: readonly Note[];
  selected: ReadonlySet<string>;
  mode: EditMode;
  setMode: (mode: EditMode) => void;
  box: SelectionBox | null;
  quantize: () => void;
  onGridPointerDown: (event: ReactPointerEvent<HTMLElement>) => void;
  onVelocityPointerDown: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerMove: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerUp: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerCancel: (event: ReactPointerEvent<HTMLElement>) => void;
  onKeyDown: (event: ReactKeyboardEvent<HTMLElement>) => void;
}

const EMPTY_NOTES: readonly Note[] = [];
const NO_EDITS: readonly PendingEdit[] = [];

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** Pointer position relative to an element's top-left corner (the element scrolls with its content). */
function localPoint(point: { clientX: number; clientY: number }, element: Element): [number, number] {
  const box = element.getBoundingClientRect();
  return [point.clientX - box.left, point.clientY - box.top];
}

/** Pending edits that a notes.list reply requested at `requestedAt` may not contain yet. */
function unconfirmed(edits: readonly PendingEdit[], requestedAt: number): readonly PendingEdit[] {
  const live = edits.filter((edit) => edit.resolvedAt === null || edit.resolvedAt >= requestedAt);
  return live.length === edits.length ? edits : live;
}

/** The engine's notes with the unconfirmed pending edits applied in the order they were sent. */
function withPending(
  notes: readonly Note[],
  edits: readonly PendingEdit[],
  requestedAt: number,
): readonly Note[] {
  let result = notes;
  for (const edit of unconfirmed(edits, requestedAt)) result = applyUpdates(result, edit.updates);
  return result;
}

/**
 * Keys the note editor always consumes while it has focus, even when it does nothing with them (no notes
 * selected, notes loading, a drag in progress): Delete/Backspace and Ctrl/Cmd+D/E are arrangement clip
 * shortcuts, which must never act on the clip selection behind the piano roll.
 */
function isReservedKey(event: ReactKeyboardEvent<HTMLElement>): boolean {
  const command = event.ctrlKey || event.metaKey;
  const key = event.key.toLowerCase();
  if (command) return !event.altKey && (key === "d" || key === "e");
  return !event.altKey && (event.key === "Delete" || event.key === "Backspace");
}

export function useNoteEditing({
  client,
  clip,
  notes,
  notesRequestedAt,
  snapStep,
  pixelsPerBeat,
  rowHeight,
  rangeStart,
  onError,
  editorRef,
}: NoteEditingInput): NoteEditing {
  const engineNotes = notes ?? EMPTY_NOTES;
  const [selectedIds, setSelectedIds] = useState<ReadonlySet<string>>(() => new Set());
  const [mode, setMode] = useState<EditMode>("select");
  const [pending, setPendingState] = useState<readonly PendingEdit[]>(NO_EDITS);
  const [drag, setDrag] = useState<DragEdit | null>(null);
  const [box, setBox] = useState<SelectionBox | null>(null);
  const gesture = useRef<Gesture | null>(null);
  const frame = useRef<number | null>(null);
  // Source of truth for the pending edits, also between a key press and the next render.
  const pendingRef = useRef<readonly PendingEdit[]>(NO_EDITS);
  const editKey = useRef(0);

  const updatePending = useCallback((change: (edits: readonly PendingEdit[]) => readonly PendingEdit[]) => {
    const next = change(pendingRef.current);
    if (next === pendingRef.current) return;
    pendingRef.current = next;
    setPendingState(next);
  }, []);

  // Edits contained in the latest notes.list reply leave the pending list.
  useEffect(() => {
    updatePending((edits) => unconfirmed(edits, notesRequestedAt));
  }, [notesRequestedAt, updatePending]);

  const baseNotes = useMemo(
    () => withPending(engineNotes, pending, notesRequestedAt),
    [engineNotes, pending, notesRequestedAt],
  );
  const displayNotes = useMemo(
    () =>
      drag === null
        ? baseNotes
        : applyUpdates(baseNotes, dragUpdates(drag, baseNotes, clip.length, snapStep)),
    [baseNotes, drag, clip.length, snapStep],
  );
  // Ids of deleted notes drop out of the selection.
  const selected = useMemo(() => {
    const ids = new Set<string>();
    for (const note of engineNotes) if (selectedIds.has(note.id)) ids.add(note.id);
    return ids;
  }, [engineNotes, selectedIds]);

  // Latest values for the event handlers (pointer and key events between renders).
  const latest = useRef({ selected, engineNotes, notesRequestedAt });
  useLayoutEffect(() => {
    latest.current = { selected, engineNotes, notesRequestedAt };
  }, [selected, engineNotes, notesRequestedAt]);

  /** The latest engine notes plus the edits still in flight: what the next edit starts from. */
  const currentNotes = useCallback(
    (): readonly Note[] =>
      withPending(latest.current.engineNotes, pendingRef.current, latest.current.notesRequestedAt),
    [],
  );

  useEffect(
    () => () => {
      if (frame.current !== null) cancelAnimationFrame(frame.current);
    },
    [],
  );

  const clipId = clip.id;
  const fail = useCallback(
    (what: string) => (reason: unknown) => onError(`Could not ${what}: ${errorText(reason)}`),
    [onError],
  );

  /** Sends one notes.update for a whole gesture; it stays pending until the engine's notes contain it. */
  const sendUpdate = useCallback(
    (updates: NoteUpdate[], what: string) => {
      if (updates.length === 0) return;
      editKey.current += 1;
      const key = editKey.current;
      updatePending((edits) => [...edits, { key, updates, resolvedAt: null }]);
      client.call("notes.update", { clipId, notes: updates }).then(
        () => {
          const resolvedAt = nextEditSequence();
          updatePending((edits) => edits.map((edit) => (edit.key === key ? { ...edit, resolvedAt } : edit)));
        },
        (reason: unknown) => {
          updatePending((edits) => edits.filter((edit) => edit.key !== key));
          fail(what)(reason);
        },
      );
    },
    [client, clipId, fail, updatePending],
  );

  const quantize = useCallback(() => {
    const ids = [...latest.current.selected];
    // Ableton: the selected notes, or all notes when nothing is selected.
    const params = ids.length > 0 ? { clipId, grid: snapStep, noteIds: ids } : { clipId, grid: snapStep };
    client.call("notes.quantize", params).catch(fail("quantize the notes"));
  }, [client, clipId, snapStep, fail]);

  const removeSelected = useCallback(() => {
    const ids = [...latest.current.selected];
    if (ids.length === 0) return;
    client.call("notes.remove", { clipId, noteIds: ids }).catch(fail("delete the notes"));
  }, [client, clipId, fail]);

  const moveSelected = useCallback(
    (beats: number, semitones: number) => {
      const ids = latest.current.selected;
      const targets = currentNotes().filter((note) => ids.has(note.id));
      const delta = clampMove(targets, { beats, semitones }, clip.length, snapStep);
      sendUpdate(moveUpdates(targets, delta), "move the notes");
    },
    [currentNotes, clip.length, snapStep, sendUpdate],
  );

  /** Song beat and pitch under a point in note-area px. */
  const toBeatPitch = useCallback(
    (x: number, y: number): [number, number] => {
      const pitch = TOP_PITCH - Math.floor(y / rowHeight);
      return [rangeStart + x / pixelsPerBeat, Math.min(TOP_PITCH, Math.max(0, pitch))];
    },
    [rangeStart, pixelsPerBeat, rowHeight],
  );

  const drawNote = useCallback(
    (songBeat: number, pitch: number) => {
      if (songBeat < clip.start) return;
      const start = Math.max(0, roundBeats(snapFloor(songBeat, snapStep) - clip.start));
      if (start >= clip.length) return;
      client
        .call("notes.add", {
          clipId,
          notes: [{ pitch, start, length: snapStep, velocity: DRAWN_VELOCITY }],
        })
        .then(({ noteIds }) => setSelectedIds(new Set(noteIds)), fail("add the note"));
    },
    [client, clipId, clip.start, clip.length, snapStep, fail],
  );

  const onGridPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      if (event.button !== 0 || gesture.current !== null || notes === null) return;
      const grid = event.currentTarget;
      const [x, y] = localPoint(event, grid);
      const target = event.target instanceof Element ? event.target : null;
      const noteElement = target?.closest<HTMLElement>("[data-note-id]") ?? null;
      const additive = event.shiftKey || event.ctrlKey || event.metaKey;
      event.preventDefault();
      editorRef.current?.focus({ preventScroll: true });
      grid.setPointerCapture(event.pointerId);
      const track: PointerTrack = {
        pointerId: event.pointerId,
        element: grid,
        clientX: event.clientX,
        clientY: event.clientY,
      };

      if (noteElement !== null) {
        const id = noteElement.dataset["noteId"] ?? "";
        const anchor = currentNotes().find((note) => note.id === id);
        if (anchor === undefined) return;
        const wasSelected = latest.current.selected.has(id);
        let ids: Set<string>;
        let clickSelect: { id: string; toggle: boolean } | null = null;
        if (!wasSelected) {
          ids = additive ? new Set([...latest.current.selected, id]) : new Set([id]);
        } else {
          ids = new Set(latest.current.selected);
          clickSelect = { id, toggle: additive };
        }
        setSelectedIds(ids);
        gesture.current = {
          ...track,
          kind: target?.closest(".pianoroll-note-edge") ? "resize" : "move",
          x0: x,
          y0: y,
          dragging: false,
          anchor,
          ids,
          clickSelect,
          edit: null,
        };
        return;
      }

      if (mode === "draw") {
        const [beat, pitch] = toBeatPitch(x, y);
        drawNote(beat, pitch);
        grid.releasePointerCapture(event.pointerId);
        return;
      }
      gesture.current = {
        ...track,
        kind: "box",
        x0: x,
        y0: y,
        dragging: false,
        base: additive ? new Set(latest.current.selected) : new Set(),
      };
    },
    [notes, mode, toBeatPitch, drawNote, editorRef, currentNotes],
  );

  const onVelocityPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      if (event.button !== 0 || gesture.current !== null || notes === null) return;
      const lane = event.currentTarget;
      const [x, y] = localPoint(event, lane);
      const shown = currentNotes();
      const ids = latest.current.selected;
      // Velocity bars sit at the note starts; grab the nearest one(s) (a chord shares one x).
      let nearest = Infinity;
      for (const note of shown) {
        const noteX = (clip.start + note.start - rangeStart) * pixelsPerBeat;
        nearest = Math.min(nearest, Math.abs(noteX - x));
      }
      if (nearest > VELOCITY_HIT_PX) return;
      const hits = shown.filter(
        (note) => Math.abs((clip.start + note.start - rangeStart) * pixelsPerBeat - x) <= nearest + 0.5,
      );
      event.preventDefault();
      editorRef.current?.focus({ preventScroll: true });
      lane.setPointerCapture(event.pointerId);
      // A bar of a selected note changes the whole selection; otherwise just the notes under the pointer.
      const grabsSelection = hits.some((note) => ids.has(note.id));
      const targetIds: ReadonlySet<string> = grabsSelection ? ids : new Set(hits.map((note) => note.id));
      if (!grabsSelection) setSelectedIds(targetIds);
      // The lane's measured height (its top border is outside), the same one the bars are drawn with.
      const edit: Extract<DragEdit, { kind: "velocity" }> = {
        kind: "velocity",
        ids: targetIds,
        velocity: velocityAt(y, lane.clientHeight),
      };
      gesture.current = {
        kind: "velocity",
        pointerId: event.pointerId,
        element: lane,
        clientX: event.clientX,
        clientY: event.clientY,
        edit,
      };
      setDrag(edit);
    },
    [notes, clip.start, rangeStart, pixelsPerBeat, editorRef, currentNotes],
  );

  /** Applies the gesture's latest pointer position to the preview, the selection box or the selection. */
  const process = useCallback(
    (current: Gesture) => {
      const [x, y] = localPoint(current, current.element);
      if (current.kind === "velocity") {
        const velocity = velocityAt(y, current.element.clientHeight);
        if (velocity === current.edit.velocity) return;
        current.edit = { ...current.edit, velocity };
        setDrag(current.edit);
        return;
      }
      if (!current.dragging) {
        if (Math.hypot(x - current.x0, y - current.y0) < DRAG_THRESHOLD_PX) return;
        current.dragging = true;
      }
      if (current.kind === "box") {
        const left = Math.min(current.x0, x);
        const top = Math.min(current.y0, y);
        const right = Math.max(current.x0, x);
        const bottom = Math.max(current.y0, y);
        const rect = { left, top, width: right - left, height: bottom - top };
        setBox((shown) =>
          shown !== null &&
          shown.left === rect.left &&
          shown.top === rect.top &&
          shown.width === rect.width &&
          shown.height === rect.height
            ? shown
            : rect,
        );
        const [startSong, highPitch] = toBeatPitch(left, top);
        const [endSong, lowPitch] = toBeatPitch(right, bottom);
        const inside = notesInBox(latest.current.engineNotes, {
          startBeat: startSong - clip.start,
          endBeat: endSong - clip.start,
          lowPitch,
          highPitch,
        });
        const next = new Set([...current.base, ...inside]);
        setSelectedIds((ids) => (sameIds(ids, next) ? ids : next));
        return;
      }
      const { anchor, ids } = current;
      const rawBeats = (x - current.x0) / pixelsPerBeat;
      let edit: DragEdit;
      if (current.kind === "move") {
        // The dragged note's start snaps to the grid; the others keep their distance to it.
        const anchorSong = clip.start + anchor.start;
        const beats = roundBeats(snapNearest(anchorSong + rawBeats, snapStep) - anchorSong);
        const semitones = -Math.round((y - current.y0) / rowHeight);
        edit = { kind: "move", ids, delta: { beats, semitones } };
      } else {
        // The dragged note's end snaps to the grid; every selected note changes length by the same amount.
        const anchorEnd = clip.start + anchor.start + anchor.length;
        edit = {
          kind: "resize",
          ids,
          deltaBeats: roundBeats(snapNearest(anchorEnd + rawBeats, snapStep) - anchorEnd),
        };
      }
      if (sameDragEdit(current.edit, edit)) return;
      current.edit = edit;
      setDrag(edit);
    },
    [toBeatPitch, clip.start, pixelsPerBeat, snapStep, rowHeight],
  );

  // Pointer moves only record the position; it is processed once per animation frame.
  const onPointerMove = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      const current = gesture.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      current.clientX = event.clientX;
      current.clientY = event.clientY;
      if (frame.current !== null) return;
      frame.current = requestAnimationFrame(() => {
        frame.current = null;
        const now = gesture.current;
        if (now !== null) process(now);
      });
    },
    [process],
  );

  const finish = useCallback(
    (event: ReactPointerEvent<HTMLElement>, commit: boolean) => {
      const current = gesture.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      gesture.current = null;
      if (frame.current !== null) {
        cancelAnimationFrame(frame.current);
        frame.current = null;
      }
      if (event.currentTarget.hasPointerCapture(event.pointerId)) {
        event.currentTarget.releasePointerCapture(event.pointerId);
      }
      if (commit) {
        // The release position counts like a last move.
        current.clientX = event.clientX;
        current.clientY = event.clientY;
        process(current);
      }
      if (current.kind === "box") {
        setBox(null);
        if (!current.dragging && commit) setSelectedIds(new Set(current.base));
        return;
      }
      setDrag(null);
      if (!commit) return;
      if (current.kind !== "velocity" && !current.dragging) {
        const click = current.clickSelect;
        if (click !== null) {
          setSelectedIds((ids) => {
            if (!click.toggle) return new Set([click.id]);
            const next = new Set(ids);
            next.delete(click.id);
            return next;
          });
        }
        return;
      }
      if (current.edit === null) return;
      // Applied to the latest notes: an agent's change to the dragged notes during the drag is kept, and
      // notes deleted meanwhile are left out.
      const updates = dragUpdates(current.edit, currentNotes(), clip.length, snapStep);
      const what =
        current.edit.kind === "move"
          ? "move the notes"
          : current.edit.kind === "resize"
            ? "resize the notes"
            : "change the velocity";
      sendUpdate(updates, what);
    },
    [process, currentNotes, clip.length, snapStep, sendUpdate],
  );

  const onPointerUp = useCallback((event: ReactPointerEvent<HTMLElement>) => finish(event, true), [finish]);
  const onPointerCancel = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => finish(event, false),
    [finish],
  );

  // Shortcuts while the note editor has focus. Handled keys stop here, so arrangement shortcuts (Delete on
  // selected clips, track keys) never see them; other keys (Space for play/stop) pass through. The reserved
  // clip keys (isReservedKey) are always consumed, even when they do nothing here.
  const onKeyDown = useCallback(
    (event: ReactKeyboardEvent<HTMLElement>) => {
      if (event.defaultPrevented || isEditableTarget(event.target)) return;
      const reserved = isReservedKey(event);
      if (reserved) {
        event.preventDefault();
        event.stopPropagation();
      }
      if (notes === null || gesture.current !== null) return;
      const command = event.ctrlKey || event.metaKey;
      const hasSelection = latest.current.selected.size > 0;
      const key = event.key;
      let handled = true;
      if (command && !event.altKey && !event.shiftKey && (key === "a" || key === "A")) {
        setSelectedIds(new Set(latest.current.engineNotes.map((note) => note.id)));
      } else if (command && !event.altKey && !event.shiftKey && (key === "u" || key === "U")) {
        if (!event.repeat) quantize();
      } else if (command || event.altKey) {
        handled = false;
      } else if (key === "Delete" || key === "Backspace") {
        if (hasSelection && !event.repeat) removeSelected();
      } else if (key === "Escape" && hasSelection) {
        setSelectedIds(new Set());
      } else if ((key === "b" || key === "B") && !event.shiftKey) {
        if (!event.repeat) setMode((value) => (value === "draw" ? "select" : "draw"));
      } else if (key === "ArrowLeft" && hasSelection) {
        moveSelected(-snapStep, 0);
      } else if (key === "ArrowRight" && hasSelection) {
        moveSelected(snapStep, 0);
      } else if (key === "ArrowUp" && hasSelection) {
        moveSelected(0, event.shiftKey ? 12 : 1);
      } else if (key === "ArrowDown" && hasSelection) {
        moveSelected(0, event.shiftKey ? -12 : -1);
      } else {
        handled = false;
      }
      if (!handled) return;
      event.preventDefault();
      event.stopPropagation();
    },
    [notes, quantize, removeSelected, moveSelected, snapStep],
  );

  return {
    displayNotes,
    selected,
    mode,
    setMode,
    box,
    quantize,
    onGridPointerDown,
    onVelocityPointerDown,
    onPointerMove,
    onPointerUp,
    onPointerCancel,
    onKeyDown,
  };
}
