// Clip editing in the arrangement (T-028): selection, create, move, resize, delete, duplicate and split.
// Every edit is sent as clip.* commands; the clips shown always come from the engine (project.get /
// project.changed). Selection, the drag preview and the split position are view state, like zoom and the
// track selection (ADR-044), and never reach the engine.
//
// Gestures (Ableton-like):
//  - click a clip: select it (and its track); Shift/Ctrl/Cmd+click toggles it in a multi-selection;
//    click an empty lane: clear the selection. The clicked position (snapped) is where Ctrl+E splits.
//  - double-click an empty part of a MIDI lane: create a one-bar MIDI clip there (clip.createMidi).
//    Double-clicking a clip belongs to the piano roll (T-030) and is not handled here.
//  - drag a clip: move it (clip.move) in time, snapped to the edit grid (Alt: no snap), and onto another
//    track of the same kind; with several clips selected they all move by the same amount in time.
//  - drag a clip's right edge: resize it (clip.resize), snapped like a move.
//  - drag a clip's left edge: trim or extend its start while its content stays at its song position, as in
//    Ableton (clip.setStart: the end stays, MIDI notes keep their song position, also hidden ones, notes that
//    would start before the new start are removed; audio: the file offset follows).
//  - selected audio clips (T-033, AudioClipBody): drag the fade-in / fade-out handle at the top corners (clip.setFades)
//    or the gain handle on the gain line up and down (clip.setGain); double-click the gain handle for 0 dB.
//  - Delete/Backspace, Ctrl+D, Ctrl+E (Cmd on macOS): delete, duplicate, split the selected clips. Keys coming
//    from inside the piano roll belong to it (its note editor uses Delete etc.) and are ignored here.
// Every gesture is one undo step: one command, or several sent as one edit.batch (all-or-nothing).
// A drag captures the pointer; losing the capture or a move without a pressed button cancels it.
import type { Clip, Gesture, Project, TimeSignature, Track } from "@vibe-daw/schema";
import {
  createContext,
  type MouseEvent as ReactMouseEvent,
  type PointerEvent as ReactPointerEvent,
  type RefObject,
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
} from "react";
import { selectionForMenu } from "../components/menuModel";
import { batchEntry, batchResult, runBatch } from "../engine/batch";
import type { EngineClient } from "../engine/rpcClient";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import { beatsPerBar, snapBeat } from "./timeline";

/** Pointer travel (px) before a press on a clip becomes a drag. */
const DRAG_THRESHOLD_PX = 3;
/** Shortest clip a resize with Alt (no snap) can make, in beats (a 64th note). */
const MIN_FREE_LENGTH_BEATS = 1 / 16;

/** A clip drawn at a previewed place while it is dragged (and until the engine's answer arrives). */
export interface ClipGhost {
  clipId: string;
  name: string;
  color: string;
  /** Px from the left edge of the arrangement content (song start). */
  left: number;
  width: number;
  /** Px from the top edge of the arrangement content (the target lane). */
  top: number;
  height: number;
}

/** What clips and lanes need from the editor; provided through ClipEditingContext. */
export interface ClipEditingValue {
  /** Selected clip ids (only clips that exist). */
  selected: ReadonlySet<string>;
  /** Clips shown as a ghost elsewhere (dragged or waiting for the engine). */
  dragged: ReadonlySet<string>;
  onClipPointerDown(event: ReactPointerEvent<HTMLElement>, clip: Clip): void;
  /** A right-click on a clip, before its menu opens: selects it unless it is already in the selection (T-157). */
  onClipContextMenu(clip: Clip): void;
  onLanePointerDown(event: ReactPointerEvent<HTMLElement>, track: Track): void;
  onLaneDoubleClick(event: ReactMouseEvent<HTMLElement>, track: Track): void;
  /**
   * Audio clip fades (T-033): one clip.setFades (one undo step). Resolves true on success. With `gesture`
   * it is a call of a live drag (T-101); failures of its "begin"/"update" calls are not reported.
   */
  setFades(clipId: string, fades: { fadeIn?: number; fadeOut?: number }, gesture?: Gesture): Promise<boolean>;
  /** Audio clip gain (T-033): one clip.setGain (one undo step). `gesture` as for setFades. */
  setGain(clipId: string, gainDb: number, gesture?: Gesture): Promise<boolean>;
}

export const ClipEditingContext = createContext<ClipEditingValue | null>(null);

type Edit =
  { kind: "move"; delta: number; trackId: string } | { kind: "resize"; start: number; length: number };

interface Drag {
  /** resize-start / resize-end: the clip's left / right edge is dragged. */
  mode: "move" | "resize-start" | "resize-end";
  pointerId: number;
  pressX: number;
  pressY: number;
  active: boolean;
  /** The clip under the pointer. */
  grabbed: Clip;
  /** Clips that move with it (the selection, or just the grabbed clip). */
  clips: readonly Clip[];
  /** Selection to keep if the press ends without a drag (a click on a selected clip selects only it). */
  clickSelection: ReadonlySet<string> | null;
  edit: Edit;
  /** Removes the window listeners of this drag. */
  stop: () => void;
}

const EMPTY: ReadonlySet<string> = new Set();
const NO_GHOSTS: readonly ClipGhost[] = [];

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

function allClips(project: Project | null): Clip[] {
  return project?.tracks.flatMap((track) => track.clips) ?? [];
}

function isOverClip(event: { target: EventTarget }): boolean {
  return event.target instanceof Element && event.target.closest("[data-clip-id]") !== null;
}

/** Beat under the pointer, from the left edge of the lane that contains `element`. */
function beatInLane(element: Element, clientX: number, pixelsPerBeat: number): number | null {
  const lane = element.closest(".lane");
  if (lane === null) return null;
  return Math.max(0, (clientX - lane.getBoundingClientRect().left) / pixelsPerBeat);
}

export function useClipEditing({
  client,
  project,
  canEdit,
  pixelsPerBeat,
  snapStep,
  contentRef,
  onSelectTrack,
  onError,
}: {
  client: EngineClient;
  project: Project | null;
  canEdit: boolean;
  pixelsPerBeat: number;
  /** Edit grid in beats (editSnapStepBeats). */
  snapStep: number;
  /** The arrangement content element: lanes are found inside it and ghosts are positioned relative to it. */
  contentRef: RefObject<HTMLElement | null>;
  /** Selects the track of a clicked clip (track selection, ADR-044). */
  onSelectTrack: (trackId: string) => void;
  onError: (message: string) => void;
}): { value: ClipEditingValue; ghosts: readonly ClipGhost[] } {
  const [selection, setSelection] = useState<ReadonlySet<string>>(EMPTY);
  const [dragGhosts, setDragGhosts] = useState<readonly ClipGhost[] | null>(null);
  // Ids of the clips of the active drag: set once when the drag starts moving, so clips do not re-render on
  // every pointer move (only the ghosts do).
  const [dragIds, setDragIds] = useState<ReadonlySet<string> | null>(null);
  // Ghosts of a sent edit, shown while the project is still the snapshot from the time of the release
  // (`base`), so the clip does not jump back before the engine's change arrives (as in LoopStrip).
  const [pending, setPending] = useState<{
    ghosts: readonly ClipGhost[];
    ids: ReadonlySet<string>;
    base: Project | null;
  } | null>(null);
  const drag = useRef<Drag | null>(null);
  /** Song position of the last click in a lane or clip; Ctrl+E splits there. */
  const splitBeat = useRef<number | null>(null);
  const exactSplitBeat = useRef<number | null>(null);

  const signature: TimeSignature | null = project?.timeSignature ?? null;
  const latest = useRef({ client, project, canEdit, pixelsPerBeat, snapStep, signature, selection });
  const callbacks = useRef({ onSelectTrack, onError });
  useEffect(() => {
    latest.current = { client, project, canEdit, pixelsPerBeat, snapStep, signature, selection };
    callbacks.current = { onSelectTrack, onError };
  });

  // Selected ids that still exist (an agent or an undo may have removed a clip).
  const selected = useMemo<ReadonlySet<string>>(() => {
    if (selection.size === 0) return EMPTY;
    const existing = new Set(allClips(project).map((clip) => clip.id));
    const kept = [...selection].filter((id) => existing.has(id));
    return kept.length === selection.size ? selection : new Set(kept);
  }, [selection, project]);

  /** Runs an edit; reports a failure as `${failure}: <reason>`. Resolves true on success. */
  const runEdit = useCallback(
    async (failure: string, edit: () => Promise<void>, quiet = false): Promise<boolean> => {
      try {
        await edit();
        return true;
      } catch (reason: unknown) {
        if (!quiet) callbacks.current.onError(`${failure}: ${errorText(reason)}`);
        return false;
      }
    },
    [],
  );

  /** Lane row (top and height in content px) of a track, or null if it is not rendered. */
  const laneBox = useCallback(
    (trackId: string): { top: number; height: number } | null => {
      const content = contentRef.current;
      const lane = content?.querySelector(`.track[data-track-id="${CSS.escape(trackId)}"] .lane`);
      if (content === null || content === undefined || lane === null || lane === undefined) return null;
      const box = lane.getBoundingClientRect();
      return { top: box.top - content.getBoundingClientRect().top, height: box.height };
    },
    [contentRef],
  );

  const ghostsFor = useCallback(
    (current: Drag): ClipGhost[] => {
      const zoom = latest.current.pixelsPerBeat;
      const ghosts: ClipGhost[] = [];
      for (const clip of current.clips) {
        const { edit } = current;
        const start = edit.kind === "move" ? clip.start + edit.delta : edit.start;
        const length = edit.kind === "resize" ? edit.length : clip.length;
        const trackId = edit.kind === "move" && current.clips.length === 1 ? edit.trackId : clip.trackId;
        const box = laneBox(trackId);
        if (box === null) continue;
        ghosts.push({
          clipId: clip.id,
          name: clip.name,
          color: clip.color,
          left: start * zoom,
          width: length * zoom,
          top: box.top,
          height: box.height,
        });
      }
      return ghosts;
    },
    [laneBox],
  );

  /** Track row under the pointer that can take the dragged clip (same kind), else `fallback`. */
  const trackAt = useCallback(
    (clientY: number, clip: Clip, fallback: string): string => {
      const rows = contentRef.current?.querySelectorAll<HTMLElement>(".track[data-track-id]") ?? [];
      for (const row of rows) {
        const box = row.getBoundingClientRect();
        if (clientY < box.top || clientY >= box.bottom) continue;
        const kind = row.dataset["trackKind"];
        const id = row.dataset["trackId"];
        return kind === clip.kind && id !== undefined ? id : fallback;
      }
      return fallback;
    },
    [contentRef],
  );

  const editFor = useCallback(
    (current: Drag, event: PointerEvent): Edit => {
      const { pixelsPerBeat: zoom, snapStep: step } = latest.current;
      const snap = (beat: number): number => (event.altKey ? Math.max(0, beat) : snapBeat(beat, step));
      const deltaBeats = (event.clientX - current.pressX) / zoom;
      const { grabbed } = current;
      const minLength = event.altKey ? MIN_FREE_LENGTH_BEATS : step;
      const grabbedEnd = grabbed.start + grabbed.length;
      if (current.mode === "resize-end") {
        const end = snap(grabbedEnd + deltaBeats);
        return { kind: "resize", start: grabbed.start, length: Math.max(minLength, end - grabbed.start) };
      }
      if (current.mode === "resize-start") {
        // An audio clip cannot start before the beginning of its file (offset 0).
        const earliest = grabbed.kind === "audio" ? Math.max(0, grabbed.start - (grabbed.offset ?? 0)) : 0;
        const latestStart = grabbedEnd - Math.min(minLength, grabbed.length);
        const start = Math.min(latestStart, Math.max(earliest, snap(grabbed.start + deltaBeats)));
        return { kind: "resize", start, length: grabbedEnd - start };
      }
      const earliest = Math.min(...current.clips.map((clip) => clip.start));
      const delta = Math.max(snap(grabbed.start + deltaBeats) - grabbed.start, -earliest);
      const previous = current.edit.kind === "move" ? current.edit.trackId : grabbed.trackId;
      const trackId =
        current.clips.length === 1 ? trackAt(event.clientY, grabbed, previous) : grabbed.trackId;
      return { kind: "move", delta, trackId };
    },
    [trackAt],
  );

  /** Sends the commands of a finished drag (nothing if the clips end where they are). */
  const commit = useCallback(
    (current: Drag): void => {
      const engine = latest.current.client;
      const { edit, grabbed } = current;
      let failure: string;
      let run: () => Promise<void>;
      if (edit.kind === "resize") {
        if (edit.start === grabbed.start && edit.length === grabbed.length) return;
        if (edit.start === grabbed.start) {
          failure = "Could not resize clip";
          run = async () => {
            await engine.call("clip.resize", { clipId: grabbed.id, length: edit.length });
          };
        } else {
          failure = "Could not trim clip";
          run = async () => {
            await engine.call("clip.setStart", { clipId: grabbed.id, start: edit.start });
          };
        }
      } else {
        const changesTrack = current.clips.length === 1 && edit.trackId !== grabbed.trackId;
        if (edit.delta === 0 && !changesTrack) return;
        const several = current.clips.length > 1;
        failure = several ? "Could not move clips" : "Could not move clip";
        // Move the clip in front first so the clips never overlap each other on the way.
        const ordered = [...current.clips].sort((a, b) =>
          edit.delta > 0 ? b.start - a.start : a.start - b.start,
        );
        const moves = ordered.map((clip) =>
          batchEntry(
            "clip.move",
            changesTrack
              ? { clipId: clip.id, start: clip.start + edit.delta, trackId: edit.trackId }
              : { clipId: clip.id, start: clip.start + edit.delta },
          ),
        );
        run = async () => {
          await runBatch(engine, several ? "Move clips" : "Move clip", moves);
        };
      }
      setPending({
        ghosts: ghostsFor(current),
        ids: new Set(current.clips.map((clip) => clip.id)),
        base: latest.current.project,
      });
      void runEdit(failure, run).then((ok) => {
        if (!ok) setPending(null);
      });
    },
    [ghostsFor, runEdit],
  );

  const endDrag = useCallback(
    (apply: boolean, event?: PointerEvent): void => {
      const current = drag.current;
      if (current === null) return;
      drag.current = null;
      current.stop();
      setDragGhosts(null);
      setDragIds(null);
      if (!current.active) {
        if (current.clickSelection !== null) setSelection(current.clickSelection);
        return;
      }
      if (apply && event !== undefined) commit(current);
    },
    [commit],
  );
  // endDrag is used by window listeners created per drag; keep the latest one reachable.
  const endDragRef = useRef(endDrag);
  useEffect(() => {
    endDragRef.current = endDrag;
  }, [endDrag]);

  const startDrag = useCallback(
    (
      event: ReactPointerEvent<HTMLElement>,
      init: Omit<Drag, "pointerId" | "pressX" | "pressY" | "active" | "stop" | "edit">,
    ) => {
      const onMove = (move: PointerEvent): void => {
        const current = drag.current;
        if (current === null || move.pointerId !== current.pointerId) return;
        // The button was released where no pointerup reached us (e.g. outside the window): cancel.
        if (move.buttons === 0) {
          endDragRef.current(false);
          return;
        }
        if (!current.active) {
          const distance = Math.hypot(move.clientX - current.pressX, move.clientY - current.pressY);
          if (distance < DRAG_THRESHOLD_PX) return;
          current.active = true;
          setDragIds(new Set(current.clips.map((clip) => clip.id)));
        }
        current.edit = editFor(current, move);
        setDragGhosts(ghostsFor(current));
      };
      const onUp = (up: PointerEvent): void => {
        if (drag.current?.pointerId !== up.pointerId) return;
        const current = drag.current;
        current.edit = current.active ? editFor(current, up) : current.edit;
        endDragRef.current(true, up);
      };
      const onCancel = (): void => endDragRef.current(false);
      const onKey = (key: KeyboardEvent): void => {
        if (key.key !== "Escape") return;
        key.preventDefault();
        endDragRef.current(false);
      };
      // Capture the pointer so the drag keeps receiving its events outside the clip and the WebView, and
      // cancel if the capture is lost (e.g. the clip is removed by an agent or the window loses the pointer).
      const captor = event.currentTarget;
      const pointerId = event.pointerId;
      try {
        captor.setPointerCapture(pointerId);
      } catch {
        // The pointer is no longer active (e.g. released already); the window listeners still end the drag.
      }
      captor.addEventListener("lostpointercapture", onCancel);
      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
      window.addEventListener("pointercancel", onCancel);
      window.addEventListener("keydown", onKey);
      const stop = (): void => {
        captor.removeEventListener("lostpointercapture", onCancel);
        if (captor.hasPointerCapture(pointerId)) captor.releasePointerCapture(pointerId);
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
        window.removeEventListener("pointercancel", onCancel);
        window.removeEventListener("keydown", onKey);
      };
      drag.current?.stop();
      drag.current = {
        ...init,
        pointerId,
        pressX: event.clientX,
        pressY: event.clientY,
        active: false,
        edit:
          init.mode === "move"
            ? { kind: "move", delta: 0, trackId: init.grabbed.trackId }
            : { kind: "resize", start: init.grabbed.start, length: init.grabbed.length },
        stop,
      };
    },
    [editFor, ghostsFor],
  );

  // Stop listening if the view goes away mid-drag.
  useEffect(() => () => drag.current?.stop(), []);

  /** Remembers where Ctrl+E splits: the clicked beat on the edit grid (exact with Alt). */
  const rememberSplitBeat = useCallback((event: ReactPointerEvent<HTMLElement>): void => {
    const beat = beatInLane(event.currentTarget, event.clientX, latest.current.pixelsPerBeat);
    if (beat === null) return;
    splitBeat.current = event.altKey ? beat : snapBeat(beat, latest.current.snapStep);
    // The exact position is the fallback when the nearest grid line is an edge of the clip.
    exactSplitBeat.current = beat;
  }, []);

  const onClipPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>, clip: Clip): void => {
      if (event.button !== 0 || !latest.current.canEdit) return;
      rememberSplitBeat(event);
      callbacks.current.onSelectTrack(clip.trackId);
      const edge =
        event.target instanceof Element
          ? event.target.closest("[data-clip-resize]")?.getAttribute("data-clip-resize")
          : null;
      const resize = edge === "start" || edge === "end";
      const current = latest.current.selection;
      const toggle = event.shiftKey || event.ctrlKey || event.metaKey;
      let next: ReadonlySet<string>;
      let clickSelection: ReadonlySet<string> | null = null;
      if (resize) {
        next = new Set([clip.id]);
      } else if (toggle) {
        const toggled = new Set(current);
        if (toggled.has(clip.id)) toggled.delete(clip.id);
        else toggled.add(clip.id);
        next = toggled;
      } else if (current.has(clip.id)) {
        // Keep the selection so it can be dragged; a click without a drag selects just this clip.
        next = current;
        clickSelection = new Set([clip.id]);
      } else {
        next = new Set([clip.id]);
      }
      setSelection(next);
      if (!next.has(clip.id)) return;
      const clips = resize
        ? [clip]
        : allClips(latest.current.project).filter((candidate) => next.has(candidate.id));
      startDrag(event, {
        mode: edge === "start" ? "resize-start" : edge === "end" ? "resize-end" : "move",
        grabbed: clip,
        clips: clips.length > 0 ? clips : [clip],
        clickSelection,
      });
    },
    [startDrag, rememberSplitBeat],
  );

  const onClipContextMenu = useCallback((clip: Clip): void => {
    if (!latest.current.canEdit || drag.current !== null) return;
    callbacks.current.onSelectTrack(clip.trackId);
    setSelection((current) => selectionForMenu(current, clip.id));
  }, []);

  const onLanePointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>): void => {
      if (event.button !== 0 || isOverClip(event)) return;
      rememberSplitBeat(event);
      if (!(event.shiftKey || event.ctrlKey || event.metaKey)) setSelection(EMPTY);
    },
    [rememberSplitBeat],
  );

  const onLaneDoubleClick = useCallback((event: ReactMouseEvent<HTMLElement>, track: Track): void => {
    const {
      client: engine,
      canEdit: editable,
      pixelsPerBeat: zoom,
      snapStep: step,
      signature: sig,
    } = latest.current;
    if (event.button !== 0 || !editable || sig === null || track.kind !== "midi" || isOverClip(event)) return;
    const beat = beatInLane(event.currentTarget, event.clientX, zoom);
    if (beat === null) return;
    const start = event.altKey ? beat : Math.floor(beat / step) * step;
    void engine.call("clip.createMidi", { trackId: track.id, start, length: beatsPerBar(sig) }).then(
      ({ clip }) => setSelection(new Set([clip.id])),
      (reason: unknown) => callbacks.current.onError(`Could not create clip: ${errorText(reason)}`),
    );
  }, []);

  // Delete/Backspace, Ctrl+D and Ctrl+E (Cmd on macOS) act on the selected clips anywhere except in text
  // fields and the piano roll, and only when nothing else (e.g. a focused track header's Delete) handled the key.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent): void => {
      if (event.defaultPrevented || event.repeat || isEditableTarget(event.target)) return;
      if (event.target instanceof Element && event.target.closest(".pianoroll") !== null) return;
      const command = event.ctrlKey || event.metaKey;
      const plain = !command && !event.altKey && !event.shiftKey;
      const action =
        plain && (event.key === "Delete" || event.key === "Backspace")
          ? "delete"
          : command && !event.altKey && !event.shiftKey && event.code === "KeyD"
            ? "duplicate"
            : command && !event.altKey && !event.shiftKey && event.code === "KeyE"
              ? "split"
              : null;
      if (action === null) return;
      const { client: engine, canEdit: editable, project: current, selection: ids } = latest.current;
      const clips = allClips(current).filter((clip) => ids.has(clip.id));
      // Ctrl+D / Ctrl+E are browser shortcuts (bookmark, search); keep them in the app.
      if (action !== "delete") event.preventDefault();
      if (!editable || clips.length === 0) return;
      event.preventDefault();
      const several = clips.length > 1;
      if (action === "delete") {
        setSelection(EMPTY);
        const commands = clips.map((clip) => batchEntry("clip.delete", { clipId: clip.id }));
        void runEdit(several ? "Could not delete clips" : "Could not delete clip", async () => {
          await runBatch(engine, several ? "Delete clips" : "Delete clip", commands);
        });
      } else if (action === "duplicate") {
        // Copies go right after the selection, as one block keeping the clips' distances.
        const first = Math.min(...clips.map((clip) => clip.start));
        const end = Math.max(...clips.map((clip) => clip.start + clip.length));
        const commands = clips.map((clip) =>
          batchEntry(
            "clip.duplicate",
            several ? { clipId: clip.id, start: clip.start + end - first } : { clipId: clip.id },
          ),
        );
        void runEdit(several ? "Could not duplicate clips" : "Could not duplicate clip", async () => {
          const results = await runBatch(engine, several ? "Duplicate clips" : "Duplicate clip", commands);
          setSelection(
            new Set(commands.map((_, index) => batchResult(results, index, "clip.duplicate").clip.id)),
          );
        });
      } else {
        const inside = (clip: Clip, beat: number | null): beat is number =>
          beat !== null && beat > clip.start && beat < clip.start + clip.length;
        const commands = clips.flatMap((clip) => {
          const beat = inside(clip, splitBeat.current)
            ? splitBeat.current
            : inside(clip, exactSplitBeat.current)
              ? exactSplitBeat.current
              : null;
          return beat === null ? [] : [batchEntry("clip.split", { clipId: clip.id, beat })];
        });
        if (commands.length === 0) return;
        const splits = commands.length > 1;
        void runEdit(splits ? "Could not split clips" : "Could not split clip", async () => {
          const results = await runBatch(engine, splits ? "Split clips" : "Split clip", commands);
          setSelection(
            new Set(
              commands.flatMap((_, index) => {
                const { first, second } = batchResult(results, index, "clip.split");
                return [first.id, second.id];
              }),
            ),
          );
        });
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [runEdit]);

  const setFades = useCallback(
    (clipId: string, fades: { fadeIn?: number; fadeOut?: number }, gesture?: Gesture): Promise<boolean> =>
      !latest.current.canEdit
        ? Promise.resolve(false)
        : runEdit(
            "Could not set the fades",
            async () => {
              await latest.current.client.call(
                "clip.setFades",
                gesture === undefined ? { clipId, ...fades } : { clipId, ...fades, gesture },
              );
            },
            gesture !== undefined && gesture.phase !== "end",
          ),
    [runEdit],
  );

  const setGain = useCallback(
    (clipId: string, gainDb: number, gesture?: Gesture): Promise<boolean> =>
      !latest.current.canEdit
        ? Promise.resolve(false)
        : runEdit(
            "Could not set the clip gain",
            async () => {
              await latest.current.client.call(
                "clip.setGain",
                gesture === undefined ? { clipId, gainDb } : { clipId, gainDb, gesture },
              );
            },
            gesture !== undefined && gesture.phase !== "end",
          ),
    [runEdit],
  );

  const visiblePending = pending !== null && pending.base === project ? pending : null;
  const ghosts = dragGhosts ?? visiblePending?.ghosts ?? NO_GHOSTS;
  // Stable per drag / per sent edit (not rebuilt on pointer moves), so the context value only changes when a
  // drag starts or ends.
  const dragged = (dragGhosts === null ? null : dragIds) ?? visiblePending?.ids ?? EMPTY;

  const value = useMemo<ClipEditingValue>(
    () => ({
      selected,
      dragged,
      onClipPointerDown,
      onClipContextMenu,
      onLanePointerDown,
      onLaneDoubleClick,
      setFades,
      setGain,
    }),
    [
      selected,
      dragged,
      onClipPointerDown,
      onClipContextMenu,
      onLanePointerDown,
      onLaneDoubleClick,
      setFades,
      setGain,
    ],
  );
  return { value, ghosts };
}
