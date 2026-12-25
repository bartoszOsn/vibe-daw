// One track header (T-029): kind icon and name, click to select, double-click to rename inline, context
// menu, Delete key, Alt+Up/Down to move, and the pointer events for drag-to-reorder (handled by TrackList,
// which knows all rows). Everything shown comes from the Track snapshot; edits go through TrackEditActions.
// T-055 adds the mixer section (TrackMixer): mute/solo, volume, pan and the level meter.
// T-075 adds the recording controls (TrackRecordControls): arm button, input and monitor selectors.
import type { Track } from "@vibe-daw/schema";
import { type PointerEvent as ReactPointerEvent, memo, useEffect, useRef } from "react";
import { TrackArmButton, TrackIoControls } from "../recording/TrackRecordControls";
import { TrackLevelMeter, TrackMixerControls, TrackMuteSolo } from "./TrackMixer";
import type { TrackEditActions } from "./useTrackEditing";

/** Maximum track name length accepted by track.rename. */
const MAX_NAME_LENGTH = 64;

const kindLabel: Record<Track["kind"], string> = {
  midi: "MIDI",
  audio: "Audio",
  return: "Return",
  group: "Group",
};

/** Pointer handlers for drag-to-reorder, provided by TrackList. */
export interface TrackDragHandlers {
  onPointerDown(event: ReactPointerEvent<HTMLElement>, trackId: string): void;
  onPointerMove(event: ReactPointerEvent<HTMLElement>): void;
  onPointerUp(event: ReactPointerEvent<HTMLElement>): void;
  onPointerCancel(): void;
}

function KindIcon({ kind }: { kind: Track["kind"] }) {
  const label = `${kindLabel[kind]} track`;
  return (
    <span className={`kind-icon kind-${kind}`} role="img" aria-label={label} title={label}>
      <svg viewBox="0 0 16 16" width="16" height="16" aria-hidden="true">
        {kind === "return" ? (
          // Return arrow (T-048: return tracks receive sends)
          <path
            d="M13 3v5a2 2 0 0 1-2 2H4M7 6.5L3.5 10 7 13.5"
            fill="none"
            stroke="currentColor"
            strokeLinejoin="round"
            strokeLinecap="round"
          />
        ) : kind === "group" ? (
          // Folder (T-122: a group holds other tracks)
          <path d="M1.5 3.5h4.5l1.5 2h7v7.5h-13z" fill="none" stroke="currentColor" strokeLinejoin="round" />
        ) : kind === "midi" ? (
          // Piano keys
          <>
            <rect x="1.5" y="2.5" width="13" height="11" rx="1" fill="none" stroke="currentColor" />
            <path d="M5.5 3v10M10.5 3v10" stroke="currentColor" />
            <path d="M4 3h3v6H4zM9 3h3v6H9z" fill="currentColor" />
          </>
        ) : (
          // Waveform
          <path
            d="M1 8h2l1.5-4 2 9 2-11 2 10 1.5-6 1 2H15"
            fill="none"
            stroke="currentColor"
            strokeLinejoin="round"
            strokeLinecap="round"
          />
        )}
      </svg>
    </span>
  );
}

function RenameInput({ track, actions }: { track: Track; actions: TrackEditActions }) {
  const inputRef = useRef<HTMLInputElement>(null);
  // Enter and Escape end editing before the blur that follows, so the blur must not rename again.
  const done = useRef(false);
  useEffect(() => {
    inputRef.current?.select();
  }, []);
  const finish = (name: string | null, restoreFocus = true): void => {
    if (done.current) return;
    done.current = true;
    actions.finishRename(track.id, name, restoreFocus);
  };
  return (
    <input
      ref={inputRef}
      className="track-name-input"
      aria-label={`Rename ${track.name}`}
      defaultValue={track.name}
      maxLength={MAX_NAME_LENGTH}
      // The input replaces the name in place; focusing it is the expected result of starting a rename.
      autoFocus
      spellCheck={false}
      onPointerDown={(event) => event.stopPropagation()}
      onDoubleClick={(event) => event.stopPropagation()}
      onKeyDown={(event) => {
        event.stopPropagation();
        if (event.key === "Enter") finish(event.currentTarget.value);
        else if (event.key === "Escape") finish(null);
      }}
      // The user went on to another element: it keeps the focus (T-201). The input is still the active element
      // only when the whole window lost the focus.
      onBlur={(event) => finish(event.currentTarget.value, document.activeElement === event.currentTarget)}
    />
  );
}

export const TrackHeader = memo(function TrackHeader({
  track,
  selected,
  renaming,
  focusSequence,
  actions,
  drag,
}: {
  track: Track;
  selected: boolean;
  renaming: boolean;
  /** Non-zero and changed when this header should take keyboard focus. */
  focusSequence: number;
  actions: TrackEditActions;
  drag: TrackDragHandlers;
}) {
  const headerRef = useRef<HTMLDivElement>(null);
  useEffect(() => {
    if (focusSequence === 0) return;
    if (actions.takeFocus(focusSequence)) headerRef.current?.focus({ preventScroll: false });
  }, [focusSequence, actions]);

  return (
    <div
      ref={headerRef}
      className="track-header"
      data-testid={`track-header-${track.id}`}
      data-selected={selected}
      tabIndex={0}
      role="group"
      aria-roledescription="track header"
      aria-label={`${track.name}, ${kindLabel[track.kind]} track${selected ? ", selected" : ""}`}
      aria-keyshortcuts="Delete F2 Alt+ArrowUp Alt+ArrowDown"
      title="Double-click to rename, drag to reorder, right-click for more"
      onPointerDown={(event) => {
        if (event.button !== 0) return;
        actions.press(track.id);
        drag.onPointerDown(event, track.id);
      }}
      onPointerMove={drag.onPointerMove}
      onPointerUp={drag.onPointerUp}
      onPointerCancel={drag.onPointerCancel}
      onLostPointerCapture={drag.onPointerCancel}
      onFocus={(event) => {
        if (event.target === event.currentTarget) actions.select(track.id);
      }}
      onDoubleClick={() => actions.startRename(track.id)}
      onContextMenu={(event) => {
        event.preventDefault();
        let { clientX: x, clientY: y } = event;
        if (x === 0 && y === 0) {
          // Opened from the keyboard (context menu key / Shift+F10): place the menu at the header.
          const box = event.currentTarget.getBoundingClientRect();
          x = box.left;
          y = box.bottom;
        }
        actions.openMenu({ x, y, trackId: track.id });
      }}
      onKeyDown={(event) => {
        if (event.target !== event.currentTarget) return;
        const plain = !event.ctrlKey && !event.metaKey && !event.altKey && !event.shiftKey;
        if (plain && (event.key === "Delete" || event.key === "Backspace")) {
          event.preventDefault();
          actions.remove(track.id, true);
        } else if (plain && (event.key === "F2" || event.key === "Enter")) {
          event.preventDefault();
          actions.startRename(track.id);
        } else if (event.altKey && (event.key === "ArrowUp" || event.key === "ArrowDown")) {
          event.preventDefault();
          actions.moveBy(track.id, event.key === "ArrowUp" ? -1 : 1);
        }
      }}
    >
      <div className="track-header-title">
        <KindIcon kind={track.kind} />
        {renaming ? (
          <RenameInput track={track} actions={actions} />
        ) : (
          <span className="track-name">{track.name}</span>
        )}
        <TrackMuteSolo track={track} />
        <TrackArmButton track={track} />
      </div>
      <div className="track-header-controls">
        <TrackIoControls track={track} />
        <TrackMixerControls track={track} />
      </div>
      <TrackLevelMeter trackId={track.id} />
    </div>
  );
});
