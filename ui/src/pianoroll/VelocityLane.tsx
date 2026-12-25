// Velocity lane under the piano roll (T-031): one bar per note at its start, as tall as its velocity
// (127 = full height). Dragging a bar sets the velocity to the value under the pointer (useNoteEditing).
// The lane sits outside the note area's scroll container and follows its horizontal scroll offset. Bars and
// the drag value both use the lane's measured inner height (its clientHeight), so a bar's top is exactly
// where a drag to that velocity ends.
import type { Note } from "@vibe-daw/schema";
import { type CSSProperties, type PointerEvent as ReactPointerEvent, useRef } from "react";
import { useElementSize } from "../layout/useElementSize";
import { velocityBarHeight } from "./noteEditing";
import { type NotesRange, isInRange } from "./noteRange";

export function VelocityLane({
  notes,
  selected,
  loop,
  offsetBeats,
  pixelsPerBeat,
  scrollLeft,
  height,
  keysWidth,
  timelineWidth,
  onPointerDown,
  onPointerMove,
  onPointerUp,
  onPointerCancel,
}: {
  notes: readonly Note[];
  selected: ReadonlySet<string>;
  /** The loop of a looped clip: the bars of notes that are not heard in it are dimmed. */
  loop: NotesRange | null;
  /** Song beat of content beat 0 minus the first shown beat. */
  offsetBeats: number;
  pixelsPerBeat: number;
  scrollLeft: number;
  /** Height of the whole lane row (border-box). */
  height: number;
  keysWidth: number;
  timelineWidth: number;
  onPointerDown: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerMove: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerUp: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerCancel: (event: ReactPointerEvent<HTMLElement>) => void;
}) {
  const laneRef = useRef<HTMLDivElement>(null);
  const measured = useElementSize(laneRef).height;
  // Until the first measurement, the lane height without the 1 px top border.
  const laneHeight = measured > 0 ? measured : height - 1;
  return (
    <div className="pianoroll-velocity" style={{ height: `${String(height)}px` }}>
      <div className="pianoroll-velocity-label" style={{ width: `${String(keysWidth)}px` }}>
        Velocity
      </div>
      <div className="pianoroll-velocity-view">
        <div
          className="pianoroll-velocity-lane"
          ref={laneRef}
          role="group"
          aria-label="Velocity lane: drag a bar to set the note velocity"
          data-testid="pianoroll-velocity-lane"
          style={{
            width: `${String(timelineWidth)}px`,
            transform: `translateX(${String(-scrollLeft)}px)`,
          }}
          onPointerDown={onPointerDown}
          onPointerMove={onPointerMove}
          onPointerUp={onPointerUp}
          onPointerCancel={onPointerCancel}
        >
          {notes.map((note) => {
            const style = {
              left: `${String((offsetBeats + note.start) * pixelsPerBeat)}px`,
              height: `${String(velocityBarHeight(note.velocity, laneHeight))}px`,
              "--note-velocity": String(note.velocity / 127),
            } as CSSProperties;
            return (
              <div
                key={note.id}
                className="pianoroll-velocity-bar"
                style={style}
                aria-hidden="true"
                data-testid="pianoroll-velocity-bar"
                data-note-id={note.id}
                data-velocity={note.velocity}
                data-selected={selected.has(note.id)}
                data-outside={(loop !== null && !isInRange(note, loop)) || undefined}
              />
            );
          })}
        </div>
      </div>
    </div>
  );
}
