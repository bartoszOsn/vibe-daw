// Loop strip above the ruler (T-032): shows the loop brace (project.loop) and edits it with the mouse.
//  - Dragging anywhere in the strip draws a new loop range from the press to the release point.
//  - Dragging one of the brace's grips (small tabs just outside its ends) moves that end.
//  - Alt+dragging the brace body moves the whole loop (same length; the start moves by whole grid steps).
//    A plain drag on the body still draws a new range, so drawing works over an existing loop too.
// Positions snap to the grid drawn at the current zoom (snapStepBeats). While dragging, the brace shows a
// preview; the release sends one transport.setLoop (one undo step) and the brace keeps showing the sent
// range until the next project snapshot arrives (or the command fails), so it does not flicker back.
// Otherwise it shows the engine's loop; whether looping is on is switched with the Loop button in the
// transport bar.
import type { Loop } from "@vibe-daw/schema";
import { type PointerEvent as ReactPointerEvent, useState } from "react";
import { snapBeat } from "./timeline";

/** Shortest loop the engine accepts (ADR-030). */
const MIN_LOOP_BEATS = 0.25;
/** A press that moves less than this does not draw a new loop (it was a click). */
const DRAG_THRESHOLD_PX = 3;

type DragMode = "draw" | "start" | "end" | "move";

type Range = { start: number; length: number };

interface Drag {
  mode: DragMode;
  pointerId: number;
  /** Snapped beat where a "draw" drag started; unsnapped press beat for a "move". */
  anchor: number;
  /** The loop when the drag started (for "move"). */
  origin: Range | null;
  pressClientX: number;
  moved: boolean;
  preview: { start: number; length: number };
}

export function LoopStrip({
  loop,
  pixelsPerBeat,
  snapStep,
  disabled,
  onSetLoop,
}: {
  loop: Loop | null;
  pixelsPerBeat: number;
  snapStep: number;
  disabled: boolean;
  /** Sends the range; resolves when the command is answered (true on success). */
  onSetLoop: (range: Range) => Promise<boolean>;
}) {
  const [drag, setDrag] = useState<Drag | null>(null);
  // A sent range, shown while the loop snapshot is still `base` (the one at the time of the release). Each
  // project.changed brings a new loop object, so this compares snapshots, not values: an undo right after
  // the drag can bring the old range back before the UI ever rendered the new one.
  const [pending, setPending] = useState<{ range: Range; base: Loop } | null>(null);
  const minLength = Math.max(snapStep, MIN_LOOP_BEATS);

  const beatAt = (event: ReactPointerEvent<HTMLDivElement>): number => {
    const left = event.currentTarget.getBoundingClientRect().left;
    return Math.max(0, (event.clientX - left) / pixelsPerBeat);
  };

  const rangeFor = (current: Drag, beat: number): { start: number; length: number } => {
    const snapped = snapBeat(beat, snapStep);
    if (current.mode === "draw") {
      const start = Math.min(current.anchor, snapped);
      const end = Math.max(current.anchor, snapped);
      return { start, length: Math.max(end - start, minLength) };
    }
    if (current.mode === "move") {
      if (current.origin === null) return current.preview;
      const delta = snapBeat(Math.abs(beat - current.anchor), snapStep) * Math.sign(beat - current.anchor);
      return { start: Math.max(0, current.origin.start + delta), length: current.origin.length };
    }
    if (loop === null) return current.preview;
    const end = loop.start + loop.length;
    if (current.mode === "start") {
      const start = Math.min(snapped, end - minLength);
      return { start: Math.max(0, start), length: end - Math.max(0, start) };
    }
    return { start: loop.start, length: Math.max(snapped, loop.start + minLength) - loop.start };
  };

  const onPointerDown = (event: ReactPointerEvent<HTMLDivElement>): void => {
    if (disabled || event.button !== 0 || drag !== null) return;
    const target = event.target as HTMLElement;
    const grip = target.dataset["grip"];
    const onBody = target.dataset["testid"] === "loop-brace";
    const mode: DragMode =
      grip === "start" || grip === "end" ? grip : event.altKey && onBody ? "move" : "draw";
    if (mode !== "draw" && loop === null) return;
    event.preventDefault();
    event.currentTarget.setPointerCapture(event.pointerId);
    const pressBeat = beatAt(event);
    const anchor = mode === "move" ? pressBeat : snapBeat(pressBeat, snapStep);
    setDrag({
      mode,
      pointerId: event.pointerId,
      anchor,
      origin: loop === null ? null : { start: loop.start, length: loop.length },
      pressClientX: event.clientX,
      moved: mode !== "draw",
      preview:
        loop !== null && mode !== "draw"
          ? { start: loop.start, length: loop.length }
          : { start: anchor, length: minLength },
    });
  };

  const onPointerMove = (event: ReactPointerEvent<HTMLDivElement>): void => {
    if (drag === null || event.pointerId !== drag.pointerId) return;
    const moved = drag.moved || Math.abs(event.clientX - drag.pressClientX) >= DRAG_THRESHOLD_PX;
    setDrag({ ...drag, moved, preview: moved ? rangeFor(drag, beatAt(event)) : drag.preview });
  };

  const onPointerUp = (event: ReactPointerEvent<HTMLDivElement>): void => {
    if (drag === null || event.pointerId !== drag.pointerId) return;
    setDrag(null);
    if (!drag.moved && Math.abs(event.clientX - drag.pressClientX) < DRAG_THRESHOLD_PX) return;
    const range = rangeFor(drag, beatAt(event));
    if (loop !== null && sameRange(range, loop)) return;
    if (loop !== null) {
      const entry = { range, base: loop };
      setPending(entry);
      void onSetLoop(range).then((ok) => {
        if (!ok) setPending((current) => (current === entry ? null : current));
      });
    } else {
      void onSetLoop(range);
    }
  };

  // A newer snapshot reports the engine's loop, so the sent range is done. Adjusting state while
  // rendering, as React recommends.
  if (pending !== null && pending.base !== loop) setPending(null);
  const pendingRange = pending !== null && pending.base === loop ? pending.range : null;
  const shown = drag?.moved === true ? drag.preview : (pendingRange ?? loop);
  const enabled = loop?.enabled ?? false;
  return (
    <div
      className="loop-strip"
      data-testid="loop-strip"
      title="Drag to set the loop range, Alt+drag the loop to move it"
      data-dragging={drag !== null}
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={onPointerUp}
      onPointerCancel={() => setDrag(null)}
      onLostPointerCapture={() => setDrag(null)}
    >
      {shown === null ? null : (
        <div
          className="loop-brace"
          role="img"
          data-testid="loop-brace"
          data-enabled={enabled}
          data-start={shown.start}
          data-length={shown.length}
          aria-label={`Loop ${enabled ? "on" : "off"}: beats ${String(shown.start)} to ${String(shown.start + shown.length)}`}
          style={{
            left: `${String(shown.start * pixelsPerBeat)}px`,
            width: `${String(shown.length * pixelsPerBeat)}px`,
          }}
        >
          <span className="loop-grip loop-grip-start" data-grip="start" data-testid="loop-grip-start" />
          <span className="loop-grip loop-grip-end" data-grip="end" data-testid="loop-grip-end" />
        </div>
      )}
    </div>
  );
}

function sameRange(a: Range, b: Range): boolean {
  return a.start === b.start && a.length === b.length;
}
