// Note editing in the piano roll (T-031, split into modules in T-170): selection and draw mode (view state),
// and the pointer and key events of the note area and the velocity lane. What a press does is decided by the
// tools in tools/, what a key does by noteShortcuts.ts, what is sent by useNoteCommands.ts. A drag shows a
// local preview and sends a single command on release, so each gesture is exactly one undo step (ADR-032).
import type { Clip, Note } from "@vibe-daw/schema";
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
import { type DragEdit, applyUpdates, dragUpdates } from "./noteEditing";
import type { NotePreview } from "./notePreview";
import { isReservedKey, runNoteShortcut } from "./noteShortcuts";
import { startBoxSelect } from "./tools/boxSelectTool";
import { startDraw } from "./tools/drawTool";
import type {
  EditContext,
  EditMode,
  GridPress,
  PointerGesture,
  PointerPoint,
  Press,
  SelectionBox,
} from "./tools/gesture";
import { startNoteDrag } from "./tools/noteDragTool";
import { startVelocityDrag } from "./tools/velocityTool";
import { useNoteCommands } from "./useNoteCommands";
import { usePendingNotes } from "./usePendingNotes";

/** The gesture in progress; the latest pointer position is processed once per animation frame. */
interface ActiveGesture {
  gesture: PointerGesture;
  pointerId: number;
  /** Element the gesture started on (pointer captured); positions are relative to it. */
  element: HTMLElement;
  clientX: number;
  clientY: number;
}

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
  /** Plays drawn and moved notes; null while the headphones switch is off. */
  preview: NotePreview | null;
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
const NO_SELECTION: ReadonlySet<string> = new Set();

/** Pointer position relative to an element's top-left corner (the element scrolls with its content). */
function localPoint(point: { clientX: number; clientY: number }, element: Element): PointerPoint {
  const box = element.getBoundingClientRect();
  return { x: point.clientX - box.left, y: point.clientY - box.top };
}

function readPress(event: ReactPointerEvent<HTMLElement>): Press {
  return {
    ...localPoint(event, event.currentTarget),
    additive: event.shiftKey || event.ctrlKey || event.metaKey,
  };
}

/** The tool for a press in the note area. */
function startGridTool(context: EditContext, press: GridPress): PointerGesture | null {
  if (press.noteId !== null) return startNoteDrag(context, press);
  return context.mode === "draw" ? startDraw(context, press) : startBoxSelect(context, press);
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
  preview,
}: NoteEditingInput): NoteEditing {
  const engineNotes = notes ?? EMPTY_NOTES;
  const [selectedIds, setSelected] = useState<ReadonlySet<string>>(NO_SELECTION);
  const [mode, setMode] = useState<EditMode>("select");
  const [drag, setDrag] = useState<DragEdit | null>(null);
  const [box, setBox] = useState<SelectionBox | null>(null);
  const active = useRef<ActiveGesture | null>(null);
  const frame = useRef<number | null>(null);

  const { baseNotes, currentNotes, addPending } = usePendingNotes(engineNotes, notesRequestedAt);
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

  const selectedRef = useRef<ReadonlySet<string>>(selected);
  const commands = useNoteCommands({
    client,
    clipId: clip.id,
    clipLength: clip.length,
    snapStep,
    selectedRef,
    setSelected,
    currentNotes,
    addPending,
    preview,
    onError,
  });

  // Latest values for the event handlers (pointer and key events between renders); null while loading.
  const contextRef = useRef<EditContext | null>(null);
  useLayoutEffect(() => {
    selectedRef.current = selected;
    contextRef.current =
      notes === null
        ? null
        : {
            clip,
            snapStep,
            pixelsPerBeat,
            rowHeight,
            rangeStart,
            mode,
            setMode,
            engineNotes: notes,
            currentNotes,
            selected,
            setSelected,
            setDrag,
            setBox,
            commands,
            preview,
          };
  }, [
    clip,
    notes,
    snapStep,
    pixelsPerBeat,
    rowHeight,
    rangeStart,
    mode,
    currentNotes,
    selected,
    commands,
    preview,
  ]);

  useEffect(
    () => () => {
      if (frame.current !== null) cancelAnimationFrame(frame.current);
    },
    [],
  );

  /** Takes the pointer for a gesture a tool started. */
  const begin = useCallback((event: ReactPointerEvent<HTMLElement>, gesture: PointerGesture) => {
    const { currentTarget: element, pointerId, clientX, clientY } = event;
    element.setPointerCapture(pointerId);
    active.current = { gesture, pointerId, element, clientX, clientY };
  }, []);

  const onGridPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      const context = contextRef.current;
      if (event.button !== 0 || active.current !== null || context === null) return;
      const target = event.target instanceof Element ? event.target : null;
      event.preventDefault();
      editorRef.current?.focus({ preventScroll: true });
      const gesture = startGridTool(context, {
        ...readPress(event),
        noteId: target?.closest<HTMLElement>("[data-note-id]")?.dataset["noteId"] ?? null,
        onEdge: target?.closest(".pianoroll-note-edge") != null,
      });
      if (gesture !== null) begin(event, gesture);
    },
    [editorRef, begin],
  );

  const onVelocityPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      const context = contextRef.current;
      if (event.button !== 0 || active.current !== null || context === null) return;
      const gesture = startVelocityDrag(context, readPress(event), event.currentTarget);
      if (gesture === null) return;
      event.preventDefault();
      editorRef.current?.focus({ preventScroll: true });
      begin(event, gesture);
    },
    [editorRef, begin],
  );

  /** Hands the gesture's latest pointer position to its tool. */
  const process = useCallback((current: ActiveGesture) => {
    const context = contextRef.current;
    if (context !== null) current.gesture.move(context, localPoint(current, current.element));
  }, []);

  // Pointer moves only record the position; it is processed once per animation frame.
  const onPointerMove = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      const current = active.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      current.clientX = event.clientX;
      current.clientY = event.clientY;
      if (frame.current !== null) return;
      frame.current = requestAnimationFrame(() => {
        frame.current = null;
        if (active.current !== null) process(active.current);
      });
    },
    [process],
  );

  const finish = useCallback(
    (event: ReactPointerEvent<HTMLElement>, commit: boolean) => {
      const current = active.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      active.current = null;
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
      if (contextRef.current !== null) current.gesture.end(contextRef.current, commit);
    },
    [process],
  );

  const onPointerUp = useCallback((event: ReactPointerEvent<HTMLElement>) => finish(event, true), [finish]);
  const onPointerCancel = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => finish(event, false),
    [finish],
  );

  // Shortcuts while the note editor has focus. Handled keys stop here, so arrangement shortcuts (Delete on
  // selected clips, track keys) never see them; other keys (Space for play/stop) pass through. The reserved
  // clip keys (isReservedKey) are always consumed, even when they do nothing here.
  const onKeyDown = useCallback((event: ReactKeyboardEvent<HTMLElement>) => {
    if (event.defaultPrevented || isEditableTarget(event.target)) return;
    if (isReservedKey(event)) {
      event.preventDefault();
      event.stopPropagation();
    }
    const context = contextRef.current;
    if (context === null || active.current !== null) return;
    if (!runNoteShortcut(event, context)) return;
    event.preventDefault();
    event.stopPropagation();
  }, []);

  return {
    displayNotes,
    selected,
    mode,
    setMode,
    box,
    quantize: commands.quantize,
    onGridPointerDown,
    onVelocityPointerDown,
    onPointerMove,
    onPointerUp,
    onPointerCancel,
    onKeyDown,
  };
}
