// The bar above the piano roll: clip name, note count, editing tools, zoom buttons and the close button.
import type { Clip } from "@vibe-daw/schema";
import { type ReactNode, useRef } from "react";
import { ChoiceControl } from "../controls/OptionControls";
import { type GridChoice, gridOptions } from "./noteGrid";
import type { EditMode } from "./tools/gesture";
import "./PianoRollToolbar.css";

/** Clip name, note count, tools (children) and the close button above the piano roll. */
export function PianoRollToolbar({
  clip,
  noteCount,
  loopInfo = null,
  notice = null,
  onClose,
  children,
}: {
  clip: Clip | null;
  noteCount: number | null;
  /** Loop sign and the notes outside the loop (looped clips only). */
  loopInfo?: ReactNode;
  /** What the last action could not do, or null. */
  notice?: string | null;
  onClose: () => void;
  children?: ReactNode;
}) {
  return (
    <div className="pianoroll-toolbar">
      <span className="pianoroll-clip-swatch" style={{ background: clip?.color }} aria-hidden="true" />
      <span className="pianoroll-clip-name" data-testid="pianoroll-clip-name">
        {clip?.name ?? "Clip not found"}
      </span>
      {noteCount === null ? null : (
        <span className="pianoroll-clip-info">
          {noteCount === 1 ? "1 note" : `${String(noteCount)} notes`}
        </span>
      )}
      {loopInfo}
      <span
        className="pianoroll-notice"
        role="status"
        title={notice ?? undefined}
        data-testid="pianoroll-notice"
      >
        {notice}
      </span>
      {children}
      <button
        type="button"
        className="pianoroll-close"
        aria-label="Close clip"
        title="Close clip"
        onClick={onClose}
      >
        ×
      </button>
    </div>
  );
}

/** The grid that lines, drawing, snapping, arrow keys and Quantize use. */
export function GridList({
  choice,
  onChoose,
  onMouseChoice,
}: {
  choice: GridChoice;
  onChoose: (choice: GridChoice) => void;
  /** Called after a choice with the mouse; with the keyboard every step through the list is a choice. */
  onMouseChoice: () => void;
}) {
  const byMouse = useRef(false);
  return (
    <div
      className="pianoroll-grid-list"
      onPointerDownCapture={() => {
        byMouse.current = true;
      }}
      onKeyDownCapture={() => {
        byMouse.current = false;
      }}
    >
      <ChoiceControl
        label="Grid"
        enabled
        title="Grid: a note value, or Adaptive to follow the zoom (Alt: no snap)"
        testId="pianoroll-grid-choice"
        onReset={() => onChoose("adaptive")}
        options={gridOptions.map((option) => option.label)}
        selected={gridOptions.findIndex((option) => option.choice === choice)}
        onSelect={(index) => {
          onChoose(gridOptions[index]?.choice ?? "adaptive");
          if (byMouse.current) onMouseChoice();
          byMouse.current = false;
        }}
      />
    </div>
  );
}

/** Draw mode and the commands on the selected notes. */
export function NoteTools({
  mode,
  setMode,
  hasNotes,
  onQuantize,
}: {
  mode: EditMode;
  setMode: (mode: EditMode) => void;
  hasNotes: boolean;
  onQuantize: () => void;
}) {
  return (
    <div className="pianoroll-tools" role="group" aria-label="Note editing">
      <button
        type="button"
        aria-pressed={mode === "draw"}
        title="Draw mode (B): click adds a note, drag sets its length (Alt: no snap)"
        data-testid="pianoroll-draw"
        onClick={() => setMode(mode === "draw" ? "select" : "draw")}
      >
        Draw
      </button>
      <button
        type="button"
        title="Quantize the selected notes, or all notes, to the grid (Ctrl+U)"
        data-testid="pianoroll-quantize"
        disabled={!hasNotes}
        onClick={onQuantize}
      >
        Quantize
      </button>
    </div>
  );
}

/** Zoom steps around the middle of the view. */
export function ZoomButtons({
  onZoomHorizontally,
  onZoomVertically,
}: {
  onZoomHorizontally: (factor: number) => void;
  onZoomVertically: (direction: 1 | -1) => void;
}) {
  return (
    <div className="pianoroll-zoom" role="group" aria-label="Piano roll zoom">
      <button
        type="button"
        aria-label="Zoom out horizontally"
        title="Zoom out horizontally (Ctrl+wheel)"
        onClick={() => onZoomHorizontally(0.5)}
      >
        H−
      </button>
      <button
        type="button"
        aria-label="Zoom in horizontally"
        title="Zoom in horizontally (Ctrl+wheel)"
        onClick={() => onZoomHorizontally(2)}
      >
        H+
      </button>
      <button
        type="button"
        aria-label="Zoom out vertically"
        title="Zoom out vertically (Alt+wheel)"
        onClick={() => onZoomVertically(-1)}
      >
        V−
      </button>
      <button
        type="button"
        aria-label="Zoom in vertically"
        title="Zoom in vertically (Alt+wheel)"
        onClick={() => onZoomVertically(1)}
      >
        V+
      </button>
    </div>
  );
}
