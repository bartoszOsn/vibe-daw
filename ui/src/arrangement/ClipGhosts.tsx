// Drag preview for clip edits (T-028): outlines of the dragged clips at the place they would land, drawn
// over the lanes in arrangement content coordinates (so a clip can be shown on another track's lane).
import type { CSSProperties } from "react";
import type { ClipGhost } from "./useClipEditing";

export function ClipGhosts({ ghosts }: { ghosts: readonly ClipGhost[] }) {
  if (ghosts.length === 0) return null;
  return (
    <div className="clip-ghosts" aria-hidden="true">
      {ghosts.map((ghost) => (
        <div
          key={ghost.clipId}
          className="clip-ghost"
          data-testid="clip-ghost"
          data-ghost-of={ghost.clipId}
          style={
            {
              left: `${String(ghost.left)}px`,
              // Inset like a clip in its lane.
              top: `calc(${String(ghost.top)}px + var(--space-1))`,
              width: `${String(ghost.width)}px`,
              height: `calc(${String(ghost.height)}px - 2 * var(--space-1))`,
              // Clip colour is project data from the engine, not a theme value.
              "--clip-color": ghost.color,
            } as CSSProperties
          }
        >
          <div className="clip-title">{ghost.name}</div>
        </div>
      ))}
    </div>
  );
}
