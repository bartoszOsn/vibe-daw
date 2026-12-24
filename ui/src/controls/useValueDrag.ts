// Pointer drag shared by every slider and knob (T-055, T-101, T-161). The value is previewed while dragging and
// sent live as gesture calls (rate-limited, see LiveGesture); the release commits the final value with the
// gesture's "end", so the whole drag is one undo step. A press that hardly moves is a click and sends nothing.
// A control that is disabled during the drag (connection lost) gives the drag up and shows the engine's value.
import type { Gesture } from "@vibe-daw/schema";
import {
  type PointerEvent as ReactPointerEvent,
  type RefObject,
  useEffect,
  useLayoutEffect,
  useRef,
} from "react";
import { type GestureSender, LiveGesture } from "../engine/liveGesture";
import { DragPosition } from "./dragPosition";

/** A press that moves less than this is a click (it may open the number field), not a drag. */
const CLICK_SLOP_PX = 3;

/** How the value maps to the control's position 0..1 (e.g. the fader curve); toValue also rounds or snaps. */
export interface ValueScale {
  toPosition(value: number): number;
  toValue(position: number): number;
}

export interface ValueDragOptions {
  value: number;
  enabled: boolean;
  scale: ValueScale;
  /** "x": to the right is more; "y": up is more. */
  axis: "x" | "y";
  /** Pixels for the whole range; without it, the width of the control. */
  travelPx?: number | undefined;
  preview: (value: number | null) => void;
  /** Sends the final value; `gesture` (phase "end") closes the live gesture if one was started. */
  commit: (value: number, gesture?: Gesture) => void;
  /** Sends one live gesture call ("begin"/"update"). */
  live?: GestureSender<number, unknown> | undefined;
}

interface DragState {
  pointerId: number;
  startX: number;
  startY: number;
  travelPx: number;
  position: DragPosition;
  startValue: number;
  value: number;
  moved: boolean;
  pressed: EventTarget;
  gesture: LiveGesture<number, unknown> | null;
}

/**
 * Handlers for the control and, for a knob, also for the number next to it. `sliderRef` is the element that takes
 * the focus and whose width is the default travel; `onClick` gets the pressed element after a press without a drag.
 */
export function useValueDrag(
  { value, enabled, scale, axis, travelPx, preview, commit, live }: ValueDragOptions,
  sliderRef: RefObject<HTMLElement | null>,
  onClick: (pressed: EventTarget) => void,
) {
  const drag = useRef<DragState | null>(null);
  // Unmounted while the button is down (e.g. the mixer hidden with Ctrl+Alt+M, or an agent deleted the track):
  // the started gesture ends now with the last value (one undo step, as AutomationRow does), so it does not stay
  // open, and swallow the undo shortcuts, until the engine closes it after its idle timeout.
  useEffect(
    () => () => {
      const state = drag.current;
      drag.current = null;
      state?.gesture?.cancel(state.value);
    },
    [],
  );
  // Connection lost: the engine keeps the last value it got and closes the gesture itself, so nothing is sent.
  useLayoutEffect(() => {
    if (enabled || drag.current === null) return;
    drag.current.gesture?.finish();
    drag.current = null;
    preview(null);
  }, [enabled, preview]);
  /** Ends the drag at its last value; does nothing if it has ended already. */
  const release = (): void => {
    const state = drag.current;
    if (state === null) return;
    drag.current = null;
    // A started gesture is always ended, also when the value came back to where it started.
    const end = state.gesture?.finish();
    if (state.moved && (state.value !== state.startValue || end !== undefined)) commit(state.value, end);
    else preview(null);
  };
  return {
    /** `from`: the value to start from if it is newer than the rendered one. */
    onPointerDown: (event: ReactPointerEvent<HTMLElement>, from = value) => {
      event.stopPropagation(); // not the header's select / drag gestures
      if (event.button !== 0 || !enabled) return;
      const start = drag.current?.value ?? from;
      release(); // a drag whose release never arrived
      event.preventDefault(); // no text selection; the focus is set here
      sliderRef.current?.focus();
      event.currentTarget.setPointerCapture(event.pointerId);
      drag.current = {
        pointerId: event.pointerId,
        startX: event.clientX,
        startY: event.clientY,
        travelPx: travelPx ?? (sliderRef.current?.getBoundingClientRect().width || 1),
        position: new DragPosition(scale.toPosition(start), event.shiftKey),
        startValue: start,
        value: start,
        moved: false,
        pressed: event.target,
        gesture: live === undefined ? null : new LiveGesture(live),
      };
    },
    onPointerMove: (event: ReactPointerEvent<HTMLElement>) => {
      const state = drag.current;
      if (state === null || state.pointerId !== event.pointerId) return;
      if ((event.buttons & 1) === 0) {
        release(); // the release never arrived (e.g. outside the window)
        return;
      }
      const dx = event.clientX - state.startX;
      const dy = event.clientY - state.startY;
      const position = state.position.move((axis === "x" ? dx : -dy) / state.travelPx, event.shiftKey);
      if (!state.moved && Math.hypot(dx, dy) < CLICK_SLOP_PX) return;
      state.moved = true;
      const next = scale.toValue(position);
      if (next === state.value) return;
      state.value = next;
      preview(next);
      state.gesture?.update(next);
    },
    onPointerUp: (event: ReactPointerEvent<HTMLElement>) => {
      event.stopPropagation();
      const state = drag.current;
      if (state === null || state.pointerId !== event.pointerId) return;
      release();
      if (!state.moved) onClick(state.pressed);
    },
    onPointerCancel: (event: ReactPointerEvent<HTMLElement>) => {
      const state = drag.current;
      if (state === null || state.pointerId !== event.pointerId) return;
      drag.current = null;
      state.gesture?.cancel(state.startValue);
      preview(null);
    },
    // Also follows every release and cancel, when the drag has ended already.
    onLostPointerCapture: (event: ReactPointerEvent<HTMLElement>) => {
      if (drag.current?.pointerId === event.pointerId) release();
    },
  };
}
