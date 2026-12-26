// Track header editing (T-029): selection, inline rename, context menu and the track.* commands behind
// them. The track list itself always comes from the engine (project.get / project.changed); this hook
// only keeps view state (which track is selected, being renamed or has the menu open) and sends commands.
// Selection is view state, like zoom: it is not part of the project and never reaches the engine.
import type { Track, TrackKind } from "@vibe-daw/schema";
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import { neighbourIndex, trackBlock } from "./trackOrder";

/** Where a context menu was opened and for which track (null = the empty part of the header column). */
export interface TrackMenuState {
  x: number;
  y: number;
  trackId: string | null;
}

/** Stable callbacks for the header column; safe to pass to memoised components. */
export interface TrackEditActions {
  select(trackId: string): void;
  /** A click on the track's header: selects it and reports it (the detail view shows its devices). */
  press(trackId: string): void;
  /** Adds a track below the selected one (or at the end; return tracks always at the end) and selects it. */
  add(kind: TrackKind): void;
  startRename(trackId: string): void;
  /**
   * Ends inline editing; renames the track if `name` (trimmed) is a different, non-blank name. With
   * `restoreFocus` the track's header gets the keyboard focus.
   */
  finishRename(trackId: string, name: string | null, restoreFocus: boolean): void;
  /**
   * Deletes the track; selects (and with `focusNext` focuses) the track that takes its place, unless the
   * user selected or focused something else in the meantime.
   */
  remove(trackId: string, focusNext: boolean): void;
  /**
   * Moves the track (a group with everything in it) to `index` and keeps focus on it. `index` is the
   * track.move index: its position after the move (trackOrder.ts).
   */
  move(trackId: string, index: number): void;
  /** Moves the track one place up (-1) or down (1) within its group; past a whole group, never into it. */
  moveBy(trackId: string, direction: -1 | 1): void;
  openMenu(menu: TrackMenuState): void;
  /** Closes the menu; with `restoreFocus` the menu's track header gets keyboard focus back. */
  closeMenu(restoreFocus: boolean): void;
  /**
   * A header answers the focus request `sequence`: how it should take the focus, or null if another element
   * got it since the request. Clears the request, so a header mounted later does not take it.
   */
  takeFocus(sequence: number): FocusOptions | null;
}

export interface TrackEditing {
  /** Selected track id, only if that track still exists. */
  selectedTrackId: string | null;
  renamingTrackId: string | null;
  menu: TrackMenuState | null;
  /** Track whose header should take keyboard focus; `sequence` changes with every request. */
  focusRequest: { trackId: string; sequence: number } | null;
  actions: TrackEditActions;
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** Whether the focus is still in a row of the deleted tracks, or nowhere because that row is already gone. */
function focusIsFreeAfterDelete(deletedIds: ReadonlySet<string>): boolean {
  const focused = document.activeElement;
  if (focused === null || focused === document.body) return true;
  const rowId = focused.closest("[data-track-id]")?.getAttribute("data-track-id") ?? null;
  return rowId !== null && deletedIds.has(rowId);
}

/**
 * Ctrl+Shift+T adds a MIDI track, Ctrl+T an audio track and Ctrl+Alt+T a return track (Cmd on macOS),
 * like Ableton Live.
 */
function shortcutKind(event: KeyboardEvent): TrackKind | null {
  if (!(event.ctrlKey || event.metaKey) || event.code !== "KeyT") return null;
  if (event.altKey) return event.shiftKey ? null : "return";
  return event.shiftKey ? "midi" : "audio";
}

export function useTrackEditing({
  client,
  tracks,
  canEdit,
  onError,
  onPressed,
}: {
  client: EngineClient;
  tracks: readonly Track[];
  canEdit: boolean;
  /** Reports a failed command (null clears the last error). */
  onError: (message: string | null) => void;
  /** Called when a track header is clicked (T-053: the detail view then shows the track's devices). */
  onPressed?: (trackId: string) => void;
}): TrackEditing {
  const [selected, setSelected] = useState<string | null>(null);
  const [renaming, setRenaming] = useState<string | null>(null);
  const [menu, setMenu] = useState<TrackMenuState | null>(null);
  const [focusRequest, setFocusRequest] = useState<TrackEditing["focusRequest"]>(null);
  // Focus request numbers keep growing after a request is cleared, so every request is a new value.
  const focusSequence = useRef(0);
  // The element that had the focus at the last request: if another one has it when the header is about to take
  // it, the user went on to that one and it keeps the focus (T-201).
  const focusedAtRequest = useRef<Element | null>(null);
  const focusOptions = useRef<FocusOptions>({});

  // Disconnected (or no project): end an inline rename, so it does not come back on reconnect. Adjusting
  // state while rendering, as React recommends.
  if (!canEdit && renaming !== null) setRenaming(null);

  // Latest values for the stable callbacks below (updated after every render).
  const latest = useRef({ client, tracks, canEdit, onError, onPressed, selected, menu });
  // A layout effect, so an event right after a render (e.g. a drop just after an agent's change) never
  // sees the previous track list.
  useLayoutEffect(() => {
    latest.current = { client, tracks, canEdit, onError, onPressed, selected, menu };
  });

  const requestFocus = useCallback((trackId: string, options: FocusOptions = {}) => {
    focusOptions.current = options;
    focusSequence.current += 1;
    focusedAtRequest.current = document.activeElement;
    setFocusRequest({ trackId, sequence: focusSequence.current });
  }, []);

  const actions = useMemo<TrackEditActions>(() => {
    const run = <T>(label: string, call: Promise<T>, then?: (result: T) => void): void => {
      latest.current.onError(null);
      call.then(then, (reason: unknown) => latest.current.onError(`${label}: ${errorText(reason)}`));
    };
    const move = (trackId: string, index: number): void => {
      const { client: engine, tracks: list, canEdit: editable } = latest.current;
      const from = list.findIndex((track) => track.id === trackId);
      if (!editable || from < 0 || index === from || index < 0 || index >= list.length) return;
      setSelected(trackId);
      // Now, not when the reply arrives: by then the user may be on another track or in a text field (T-201).
      // Reordering the rows does not lose the focus: React restores it after moving DOM nodes.
      requestFocus(trackId);
      run("Could not move track", engine.call("track.move", { trackId, index }));
    };
    return {
      select: (trackId) => setSelected(trackId),
      press: (trackId) => {
        setSelected(trackId);
        latest.current.onPressed?.(trackId);
      },
      add: (kind) => {
        const { client: engine, tracks: list, canEdit: editable, selected: current } = latest.current;
        if (!editable) return;
        const selectedIndex = list.findIndex((track) => track.id === current);
        // Return tracks go after all tracks, as in Ableton Live.
        const params =
          selectedIndex >= 0 && kind !== "return" ? { kind, index: selectedIndex + 1 } : { kind };
        run("Could not add track", engine.call("track.create", params), ({ track }) => setSelected(track.id));
      },
      startRename: (trackId) => {
        if (!latest.current.canEdit) return;
        setSelected(trackId);
        setRenaming(trackId);
      },
      finishRename: (trackId, name, restoreFocus) => {
        setRenaming(null);
        if (restoreFocus) requestFocus(trackId);
        const { client: engine, tracks: list, canEdit: editable } = latest.current;
        const next = name?.trim() ?? "";
        const track = list.find((candidate) => candidate.id === trackId);
        if (!editable || next === "" || track === undefined || track.name === next) return;
        run("Could not rename track", engine.call("track.rename", { trackId, name: next }));
      },
      remove: (trackId, focusNext) => {
        const { client: engine, tracks: list, canEdit: editable } = latest.current;
        if (!editable) return;
        // A group goes with everything in it (T-123).
        const block = trackBlock(list, trackId);
        const neighbour = block === null ? undefined : (list[block.end] ?? list[block.start - 1]);
        const deletedIds = new Set(list.slice(block?.start, block?.end).map((track) => track.id));
        run("Could not delete track", engine.call("track.delete", { trackId }), () => {
          if (neighbour === undefined) return;
          // The user may have gone on to something else since: leave the selection and the focus there (T-201),
          // except on a track that was deleted along with the group.
          setSelected((current) => (current !== null && deletedIds.has(current) ? neighbour.id : current));
          if (focusNext && focusIsFreeAfterDelete(deletedIds)) requestFocus(neighbour.id);
        });
      },
      move,
      moveBy: (trackId, direction) => {
        const index = neighbourIndex(latest.current.tracks, trackId, direction);
        if (index !== null) move(trackId, index);
      },
      openMenu: (next) => {
        if (next.trackId !== null) setSelected(next.trackId);
        setMenu(next);
      },
      closeMenu: (restoreFocus) => {
        const owner = latest.current.menu?.trackId ?? null;
        // A scroll closes the menu too: do not undo it.
        if (restoreFocus && owner !== null) requestFocus(owner, { preventScroll: true });
        setMenu(null);
      },
      takeFocus: (sequence) => {
        setFocusRequest((current) => (current?.sequence === sequence ? null : current));
        const focused = document.activeElement;
        const isFree = focused === null || focused === document.body || focused === focusedAtRequest.current;
        return isFree ? focusOptions.current : null;
      },
    };
  }, [requestFocus]);

  // Add-track shortcuts work anywhere except while typing in a text field. Holding the keys adds one track
  // (key repeats are swallowed, so the browser does not act on them either).
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent): void => {
      if (event.defaultPrevented) return;
      const kind = shortcutKind(event);
      if (kind === null) return;
      if (isEditableTarget(event.target)) return;
      event.preventDefault();
      if (event.repeat) return;
      actions.add(kind);
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [actions]);

  const exists = (id: string | null): id is string => id !== null && tracks.some((track) => track.id === id);
  return {
    selectedTrackId: exists(selected) ? selected : null,
    renamingTrackId: exists(renaming) && canEdit ? renaming : null,
    menu: menu !== null && (menu.trackId === null || exists(menu.trackId)) ? menu : null,
    focusRequest,
    actions,
  };
}
