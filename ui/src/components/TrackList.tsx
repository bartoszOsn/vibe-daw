import type { Track } from "@vibe-daw/schema";
import {
  type CSSProperties,
  type PointerEvent as ReactPointerEvent,
  memo,
  useContext,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
} from "react";
import { AutomationRow } from "../arrangement/AutomationRow";
import { ClipView } from "../arrangement/ClipView";
import { type TrackDragHandlers, TrackHeader } from "../arrangement/TrackHeader";
import { ClipEditingContext } from "../arrangement/useClipEditing";
import type { NotesByClip } from "../arrangement/useClipNotes";
import type { PeaksByClip } from "../arrangement/useClipPeaks";
import type { TrackEditActions, TrackEditing } from "../arrangement/useTrackEditing";
import { RecordingClip } from "../recording/RecordingClip";

// Ableton-like palette (--track-palette-N in theme/tokens.css); a track without a colour of its own
// (Track.color) gets one derived from its id, so it stays stable.
const TRACK_PALETTE_SIZE = 8;

function colorFor(id: string): string {
  let hash = 0;
  for (const char of id) hash = (hash * 31 + char.charCodeAt(0)) >>> 0;
  return `var(--track-palette-${hash % TRACK_PALETTE_SIZE})`;
}

/** Pointer travel (px) before a press on a header becomes a drag. */
const DRAG_THRESHOLD_PX = 4;

interface DragState {
  trackId: string;
  pointerId: number;
  from: number;
  startY: number;
  active: boolean;
  /** Position the track would have after the drop (the track.move index). */
  target: number;
}

/** Where to draw the drop marker: above row `row` ("before") or below the last row ("after"). */
interface DropMarker {
  trackId: string;
  row: number;
  edge: "before" | "after";
}

/**
 * Index the dragged track gets when dropped at `clientY`: the gap between rows nearest to the pointer,
 * minus one if that gap is below the track's current row.
 */
function dropIndex(rows: readonly Element[], from: number, clientY: number): number {
  let gap = 0;
  for (const row of rows) {
    const box = row.getBoundingClientRect();
    if (clientY > box.top + box.height / 2) gap++;
  }
  return gap > from ? gap - 1 : gap;
}

function markerFor(trackId: string, target: number, from: number, count: number): DropMarker | null {
  if (target === from) return null;
  // Moving up: the track lands above row `target`; moving down: below it (= above the next row).
  if (target < from) return { trackId, row: target, edge: "before" };
  if (target + 1 < count) return { trackId, row: target + 1, edge: "before" };
  return { trackId, row: count - 1, edge: "after" };
}

/** Drag-to-reorder over the track rows; sends one track.move on drop. */
function useTrackDrag(tracks: readonly Track[], actions: TrackEditActions) {
  const listRef = useRef<HTMLUListElement>(null);
  const drag = useRef<DragState | null>(null);
  const tracksRef = useRef(tracks);
  // A layout effect, so the list matches the rendered rows before the next pointer event: with a passive
  // effect a pointerup right after an agent's change could aim with the new rows but the old track list.
  useLayoutEffect(() => {
    tracksRef.current = tracks;
  }, [tracks]);
  const [marker, setMarker] = useState<DropMarker | null>(null);
  const [draggedTrackId, setDraggedTrackId] = useState<string | null>(null);

  const handlers = useMemo<TrackDragHandlers>(() => {
    /**
     * Updates the drag's source index and drop target from the current track list and rows. Returns false
     * if the dragged track no longer exists.
     */
    const aim = (state: DragState, clientY: number): boolean => {
      const from = tracksRef.current.findIndex((track) => track.id === state.trackId);
      if (from < 0) return false;
      state.from = from;
      state.target = dropIndex(Array.from(listRef.current?.children ?? []), from, clientY);
      return true;
    };
    const end = (): void => {
      drag.current = null;
      setMarker(null);
      setDraggedTrackId(null);
    };
    return {
      onPointerDown: (event: ReactPointerEvent<HTMLElement>, trackId: string) => {
        const from = tracksRef.current.findIndex((track) => track.id === trackId);
        if (from < 0) return;
        drag.current = {
          trackId,
          pointerId: event.pointerId,
          from,
          startY: event.clientY,
          active: false,
          target: from,
        };
        event.currentTarget.setPointerCapture(event.pointerId);
      },
      onPointerMove: (event: ReactPointerEvent<HTMLElement>) => {
        const state = drag.current;
        if (state === null || state.pointerId !== event.pointerId) return;
        if (!state.active && Math.abs(event.clientY - state.startY) < DRAG_THRESHOLD_PX) return;
        if (!state.active) {
          state.active = true;
          setDraggedTrackId(state.trackId);
        }
        if (!aim(state, event.clientY)) {
          end();
          return;
        }
        setMarker(markerFor(state.trackId, state.target, state.from, tracksRef.current.length));
      },
      onPointerUp: (event: ReactPointerEvent<HTMLElement>) => {
        const state = drag.current;
        if (state === null || state.pointerId !== event.pointerId) return;
        end();
        // The track list may have changed since the last move (an agent added, deleted or moved tracks):
        // aim again against the current rows.
        if (state.active && aim(state, event.clientY) && state.target !== state.from)
          actions.move(state.trackId, state.target);
      },
      onPointerCancel: end,
    };
  }, [actions]);

  return { listRef, handlers, marker, draggedTrackId };
}

/** A track's lane: its clips at their beat positions over the bar grid (grid spacing from CSS variables). */
const Lane = memo(function Lane({
  track,
  notes,
  peaks,
  pixelsPerBeat,
}: {
  track: Track;
  notes: NotesByClip;
  peaks: PeaksByClip;
  pixelsPerBeat: number;
}) {
  const editing = useContext(ClipEditingContext);
  return (
    <div
      className="lane"
      data-testid={`lane-${track.id}`}
      onPointerDown={editing === null ? undefined : (event) => editing.onLanePointerDown(event, track)}
      onDoubleClick={editing === null ? undefined : (event) => editing.onLaneDoubleClick(event, track)}
    >
      {track.clips.map((clip) => (
        <ClipView
          key={clip.id}
          clip={clip}
          notes={notes.get(clip.id)?.notes}
          peaks={peaks.get(clip.id)}
          pixelsPerBeat={pixelsPerBeat}
        />
      ))}
      {track.kind === "return" || track.kind === "group" ? null : (
        <RecordingClip trackId={track.id} pixelsPerBeat={pixelsPerBeat} />
      )}
    </div>
  );
});

/** Track rows: lane on the left (scrolls with the timeline), header on the right (stays in view). */
export const TrackList = memo(function TrackList({
  tracks,
  loaded,
  notes,
  peaks,
  pixelsPerBeat,
  selectedTrackId,
  renamingTrackId,
  focusRequest,
  actions,
  automationShown,
}: {
  tracks: readonly Track[];
  loaded: boolean;
  notes: NotesByClip;
  peaks: PeaksByClip;
  pixelsPerBeat: number;
  selectedTrackId: string | null;
  renamingTrackId: string | null;
  focusRequest: TrackEditing["focusRequest"];
  actions: TrackEditActions;
  /** Automation mode (T-078): each track gets its automation lane (AutomationContext) under its row. */
  automationShown: boolean;
}) {
  const { listRef, handlers, marker, draggedTrackId } = useTrackDrag(tracks, actions);
  return (
    <div className="tracks-area">
      <ul className="tracks" aria-label="Tracks" ref={listRef}>
        {tracks.map((track, index) => (
          <li
            key={track.id}
            className="track"
            aria-label={track.name}
            aria-current={track.id === selectedTrackId ? "true" : undefined}
            data-track-id={track.id}
            data-track-kind={track.kind}
            data-drag-source={track.id === draggedTrackId || undefined}
            data-drop={marker?.row === index ? marker.edge : undefined}
            data-automation={automationShown || undefined}
            style={{ "--track-color": track.color ?? colorFor(track.id) } as CSSProperties}
          >
            <Lane track={track} notes={notes} peaks={peaks} pixelsPerBeat={pixelsPerBeat} />
            <TrackHeader
              track={track}
              index={index}
              trackCount={tracks.length}
              selected={track.id === selectedTrackId}
              renaming={track.id === renamingTrackId}
              focusSequence={focusRequest?.trackId === track.id ? focusRequest.sequence : 0}
              actions={actions}
              drag={handlers}
            />
            {automationShown ? <AutomationRow track={track} /> : null}
          </li>
        ))}
      </ul>
      {loaded && tracks.length === 0 ? <p className="tracks-empty">No tracks yet</p> : null}
    </div>
  );
});
