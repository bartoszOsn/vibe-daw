// Note editing in the piano roll (T-031, split into modules in T-170): selection and draw mode (view state),
// and the pointer and key events of the note area and the velocity lane. What a press does is decided by the
// tools in tools/, what a key does by noteShortcuts.ts, what is sent by useNoteCommands.ts. A drag shows a
// local preview and sends a single command on release, so each gesture is exactly one undo step (ADR-032).
import type { Clip, Note, NoteInput } from "@vibe-daw/schema";
import {
  type KeyboardEvent as ReactKeyboardEvent,
  type MouseEvent as ReactMouseEvent,
  type PointerEvent as ReactPointerEvent,
  type RefObject,
  type SetStateAction,
  useCallback,
  useEffect,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
} from "react";
import { selectionForMenu } from "../components/menuModel";
import type { EngineClient } from "../engine/rpcClient";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import type { TransportStore } from "../transport/transportStore";
import { type DragEdit, applyUpdates, dragCopies, dragUpdates } from "./noteEditing";
import type { NotePreview } from "./notePreview";
import { lastNoteLength } from "./lastNoteLength";
import { isReservedKey, runNoteShortcut } from "./noteShortcuts";
import type {
  EditContext,
  EditMode,
  NoteZone,
  PointerGesture,
  PointerPoint,
  Press,
  SelectionBox,
} from "./tools/gesture";
import { type ClickMemory, startGridTool } from "./tools/gridTool";
import { startVelocityDrag } from "./tools/velocityTool";
import { useNoteClipboard } from "./useNoteClipboard";
import { type ArrivingNotes, useNoteCommands } from "./useNoteCommands";
import { usePendingNotes } from "./usePendingNotes";

/** The gesture in progress; the latest pointer position is processed once per animation frame. */
interface ActiveGesture {
  gesture: PointerGesture;
  pointerId: number;
  /** Element the gesture started on (pointer captured); positions are relative to it. */
  element: HTMLElement;
  clientX: number;
  clientY: number;
  /** Alt is held. */
  altKey: boolean;
  /** Ctrl or Cmd is held. */
  copyKey: boolean;
}

export interface NoteEditingInput {
  client: EngineClient;
  clip: Clip;
  /** The notes from notes.list that are shown (null while loading). */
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
  /** Ctrl+V pastes at the playhead. */
  transport: TransportStore;
}

export interface NoteEditing {
  /** Notes to show: the engine's notes with the pending edits and the current drag applied. */
  displayNotes: readonly Note[];
  /** New notes the engine does not have yet: the one being drawn, dragged copies and those just sent. */
  drafts: readonly NoteInput[];
  selected: ReadonlySet<string>;
  mode: EditMode;
  setMode: (mode: EditMode) => void;
  box: SelectionBox | null;
  /** Where Ctrl+V pastes, in content beats; null = at the playhead. */
  pasteBeat: number | null;
  /** What the last action could not do, or null. */
  notice: string | null;
  quantize: () => void;
  onGridPointerDown: (event: ReactPointerEvent<HTMLElement>) => void;
  /** A right-click in the grid: selects the note under the mouse unless it is already in the selection (T-157). */
  onGridContextMenu: (event: ReactMouseEvent<HTMLElement>) => void;
  onVelocityPointerDown: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerMove: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerUp: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerCancel: (event: ReactPointerEvent<HTMLElement>) => void;
  onKeyDown: (event: ReactKeyboardEvent<HTMLElement>) => void;
}

const EMPTY_NOTES: readonly Note[] = [];
const NO_SELECTION: ReadonlySet<string> = new Set();

/** Pointer position relative to an element's top-left corner (the element scrolls with its content). */
function localPoint(
  point: Pick<ActiveGesture, "clientX" | "clientY" | "altKey" | "copyKey">,
  element: Element,
): PointerPoint {
  const box = element.getBoundingClientRect();
  return {
    x: point.clientX - box.left,
    y: point.clientY - box.top,
    free: point.altKey,
    copy: point.copyKey,
  };
}

/** Pointer position and held keys of an event. */
function readPointer(
  event: ReactPointerEvent<HTMLElement>,
): Pick<ActiveGesture, "clientX" | "clientY" | "altKey" | "copyKey"> {
  const { clientX, clientY, altKey } = event;
  return { clientX, clientY, altKey, copyKey: event.ctrlKey || event.metaKey };
}

function readPress(event: ReactPointerEvent<HTMLElement>): Press {
  return {
    ...localPoint(readPointer(event), event.currentTarget),
    additive: event.shiftKey || event.ctrlKey || event.metaKey,
    time: event.timeStamp,
  };
}

/** The zone of a note that an element inside it stands for (Notes.tsx). */
function noteZone(target: Element | null): NoteZone {
  const zone = target?.closest<HTMLElement>("[data-note-zone]")?.dataset["noteZone"];
  return zone === "start" || zone === "end" ? zone : "body";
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
  transport,
}: NoteEditingInput): NoteEditing {
  const engineNotes = notes ?? EMPTY_NOTES;
  const [selectedIds, setSelected] = useState<ReadonlySet<string>>(NO_SELECTION);
  const [mode, setMode] = useState<EditMode>("select");
  const [drag, setDrag] = useState<DragEdit | null>(null);
  const [draft, setDraft] = useState<NoteInput | null>(null);
  const [box, setBox] = useState<SelectionBox | null>(null);
  const active = useRef<ActiveGesture | null>(null);
  const frame = useRef<number | null>(null);
  const clicks = useRef<ClickMemory>({ last: null, finished: null });
  const [notice, setNotice] = useState<string | null>(null);

  const { baseNotes, addedNotes, currentNotes, currentAddedNotes, addPending } = usePendingNotes(
    engineNotes,
    notesRequestedAt,
  );
  const displayNotes = useMemo(
    () => (drag === null ? baseNotes : applyUpdates(baseNotes, dragUpdates(drag, baseNotes, clip))),
    [baseNotes, drag, clip],
  );
  const drafts = useMemo(
    () => [
      ...addedNotes,
      ...(drag === null ? [] : dragCopies(drag, baseNotes, clip)),
      ...(draft === null ? [] : [draft]),
    ],
    [addedNotes, drag, baseNotes, clip, draft],
  );
  // Ids of deleted notes drop out of the selection.
  const selected = useMemo(() => {
    const ids = new Set<string>();
    for (const note of engineNotes) if (selectedIds.has(note.id)) ids.add(note.id);
    return ids;
  }, [engineNotes, selectedIds]);

  const selectedRef = useRef<ReadonlySet<string>>(selected);
  const arrivingRef = useRef<ArrivingNotes>(null);
  /** For the tools and shortcuts: what the user selects counts instead of notes still on their way. */
  const selectByUser = useCallback((ids: SetStateAction<ReadonlySet<string>>) => {
    arrivingRef.current = null;
    setSelected(ids);
  }, []);
  const commands = useNoteCommands({
    client,
    clip,
    snapStep,
    selectedRef,
    arrivingRef,
    setSelected,
    currentNotes,
    addPending,
    preview,
    onError,
  });
  const { clipboard, pasteBeat } = useNoteClipboard({
    client,
    clip,
    engineNotes,
    notesRequestedAt,
    snapStep,
    transport,
    selectedRef,
    arrivingRef,
    setSelected,
    currentNotes,
    currentAddedNotes,
    commands,
    setNotice,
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
            currentAddedNotes,
            selected,
            setSelected: selectByUser,
            setDrag,
            setDraft,
            setBox,
            commands,
            clipboard,
            newNoteLength: () => lastNoteLength() ?? snapStep,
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
    currentAddedNotes,
    selected,
    selectByUser,
    commands,
    clipboard,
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
    const { currentTarget: element, pointerId } = event;
    element.setPointerCapture(pointerId);
    element.dataset["gesture"] = gesture.kind;
    active.current = { gesture, pointerId, element, ...readPointer(event) };
  }, []);

  const onGridPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      const context = contextRef.current;
      if (event.button !== 0 || active.current !== null || context === null) return;
      const target = event.target instanceof Element ? event.target : null;
      event.preventDefault();
      setNotice(null);
      editorRef.current?.focus({ preventScroll: true });
      const gesture = startGridTool(
        context,
        {
          ...readPress(event),
          noteId: target?.closest<HTMLElement>("[data-note-id]")?.dataset["noteId"] ?? null,
          zone: noteZone(target),
        },
        clicks.current,
      );
      if (gesture !== null) begin(event, gesture);
    },
    [editorRef, begin],
  );

  const onGridContextMenu = useCallback(
    (event: ReactMouseEvent<HTMLElement>) => {
      const note =
        event.target instanceof Element ? event.target.closest<HTMLElement>("[data-note-id]") : null;
      const noteId = note?.dataset["noteId"];
      if (noteId === undefined || active.current !== null) return;
      selectByUser((current) => selectionForMenu(current, noteId));
    },
    [selectByUser],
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
    if (context === null) return;
    current.gesture.move(context, localPoint(current, current.element));
    // Ctrl turns a move into a copy. After the release the gesture is no longer the active one.
    if (active.current === current) current.element.dataset["gesture"] = current.gesture.kind;
  }, []);

  /** Processes the recorded position once per animation frame. */
  const schedule = useCallback(() => {
    if (frame.current !== null) return;
    frame.current = requestAnimationFrame(() => {
      frame.current = null;
      if (active.current !== null) process(active.current);
    });
  }, [process]);

  // Alt or Ctrl (Cmd) pressed or released during a drag takes effect without a mouse move. Where a single Alt opens
  // a menu (Windows), that is prevented while the note editor is in use, or the next key press would go to the menu.
  useEffect(() => {
    const onModifier = (event: KeyboardEvent): void => {
      const current = active.current;
      if ((event.key === "Control" || event.key === "Meta") && current !== null) {
        current.copyKey = event.ctrlKey || event.metaKey;
        schedule();
      }
      if (event.key !== "Alt") return;
      if (current === null && document.activeElement !== editorRef.current) return;
      event.preventDefault();
      if (current === null) return;
      current.altKey = event.type === "keydown";
      schedule();
    };
    window.addEventListener("keydown", onModifier, true);
    window.addEventListener("keyup", onModifier, true);
    return () => {
      window.removeEventListener("keydown", onModifier, true);
      window.removeEventListener("keyup", onModifier, true);
    };
  }, [editorRef, schedule]);

  // Pointer moves only record the position.
  const onPointerMove = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      const current = active.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      Object.assign(current, readPointer(event));
      schedule();
    },
    [schedule],
  );

  const finish = useCallback(
    (event: ReactPointerEvent<HTMLElement>, commit: boolean) => {
      const current = active.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      active.current = null;
      delete current.element.dataset["gesture"];
      if (frame.current !== null) {
        cancelAnimationFrame(frame.current);
        frame.current = null;
      }
      if (event.currentTarget.hasPointerCapture(event.pointerId)) {
        event.currentTarget.releasePointerCapture(event.pointerId);
      }
      if (commit) {
        // The release position counts like a last move.
        Object.assign(current, readPointer(event));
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
    if (!event.repeat) setNotice(null);
    const context = contextRef.current;
    if (context === null || active.current !== null) return;
    if (!runNoteShortcut(event, context)) return;
    event.preventDefault();
    event.stopPropagation();
  }, []);

  return {
    displayNotes,
    drafts,
    selected,
    mode,
    setMode,
    box,
    pasteBeat,
    notice,
    quantize: commands.quantize,
    onGridPointerDown,
    onGridContextMenu,
    onVelocityPointerDown,
    onPointerMove,
    onPointerUp,
    onPointerCancel,
    onKeyDown,
  };
}
