// The bar above the piano roll: clip name, note count, editing tools, zoom buttons and the close button.
import type { Clip } from "@vibe-daw/schema";
import type { ReactNode } from "react";
import type { EditMode } from "./tools/gesture";

/** Clip name, note count, tools (children) and the close button above the piano roll. */
export function PianoRollToolbar({
  clip,
  noteCount,
  onClose,
  children,
}: {
  clip: Clip | null;
  noteCount: number | null;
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
      <span className="pianoroll-toolbar-spacer" />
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
