// Pointer drag shared by every slider and knob (T-055, T-101, T-161) and by the points of the graphical panels, which
// change up to two values at once (T-163). The values are previewed while dragging and sent live as gesture calls
// (rate-limited, see LiveGesture); the release commits the final values with the gestures' "end", so the whole drag is
// one undo step, also with two values (endTogether). A press that hardly moves is a click and sends nothing.
// A value whose pointer is at its start position is exactly the start value, never a rounded one: a sideways drag of a
// point leaves its other value alone, and a drag back to the start changes nothing.
// A control that is disabled during the drag (connection lost) gives the drag up and shows the engine's values.
// The element can disappear during the drag while the owner of the value lives on (T-165): the drag then ends as with a
// release, so that the owner does not keep showing the preview.
import type { Gesture } from "@vibe-daw/schema";
import {
  type PointerEvent as ReactPointerEvent,
  type RefObject,
  useEffect,
  useLayoutEffect,
  useRef,
} from "react";
import { endTogether, type GestureSender, LiveGesture } from "../engine/liveGesture";
import { DragPosition } from "./dragPosition";

/** A press that moves less than this is a click (it may open the number field), not a drag. */
const CLICK_SLOP_PX = 3;

/** How the value maps to the control's position 0..1 (e.g. the fader curve); toValue also rounds or snaps. */
export interface ValueScale {
  toPosition(value: number): number;
  toValue(position: number): number;
}

/** One value changed by a drag along one axis. */
export interface DragAxis {
  value: number;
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

export interface ValueDragOptions extends DragAxis {
  enabled: boolean;
}

interface DraggedValue {
  position: DragPosition;
  travelPx: number;
  startValue: number;
  value: number;
  live: GestureSender<number, unknown> | undefined;
  gesture: LiveGesture<number, unknown> | null;
}

interface DragState {
  pointerId: number;
  startX: number;
  startY: number;
  moved: boolean;
  pressed: EventTarget;
  /** One per axis, in the order of the options. */
  values: DraggedValue[];
}

/** Ends the started gestures of a drag as one undo step; the result has one entry per axis, in order. */
function endGestures(values: readonly DraggedValue[]): (Gesture | undefined)[] {
  const live = values.flatMap(({ gesture, value }) => (gesture === null ? [] : [{ gesture, value }]));
  const ends = endTogether(live);
  return values.map(({ gesture }) => ends[live.findIndex((entry) => entry.gesture === gesture)]);
}

/** Ends a drag without a commit: its started gestures end with their current values. */
function abandon(values: readonly DraggedValue[]): void {
  const ends = endGestures(values);
  values.forEach(({ value, live }, index) => {
    const end = ends[index];
    if (end !== undefined) void live?.(value, end).catch(() => undefined);
  });
}

/**
 * Handlers for a control that changes `axes.length` values. `controlRef` is the element that takes the focus and
 * whose width is the default travel; `onClick` gets the pressed element after a press without a drag.
 */
export function useAxesDrag(
  axes: readonly DragAxis[],
  enabled: boolean,
  controlRef: RefObject<HTMLElement | null>,
  onClick: (pressed: EventTarget) => void,
) {
  const drag = useRef<DragState | null>(null);
  const latest = useRef(axes);
  useLayoutEffect(() => {
    latest.current = axes;
  });
  // Unmounted while the button is down (e.g. the mixer hidden with Ctrl+Alt+M, or an agent deleted the track):
  // the started gestures end now with the last values (one undo step, as AutomationRow does), so they do not stay
  // open, and swallow the undo shortcuts, until the engine closes them after its idle timeout. Every value is committed
  // or its preview ended, because what shows it may still be there (T-165).
  useEffect(
    () => () => {
      const state = drag.current;
      if (state === null) return;
      drag.current = null;
      const ends = endGestures(state.values);
      state.values.forEach(({ value }, index) => {
        const [axis, end] = [latest.current[index], ends[index]];
        if (end === undefined) axis?.preview(null);
        else axis?.commit(value, end);
      });
    },
    [],
  );
  // Connection lost: the engine keeps the last values it got and closes the gestures itself, so nothing is sent.
  useLayoutEffect(() => {
    if (enabled || drag.current === null) return;
    for (const { gesture } of drag.current.values) gesture?.finish();
    drag.current = null;
    for (const axis of latest.current) axis.preview(null);
  }, [enabled]);
  /** Ends the drag at its last values; does nothing if it has ended already. */
  const release = (): void => {
    const state = drag.current;
    if (state === null) return;
    drag.current = null;
    // A started gesture is always ended, also when the value came back to where it started.
    const ends = endGestures(state.values);
    state.values.forEach(({ value, startValue }, index) => {
      const end = ends[index];
      if (state.moved && (value !== startValue || end !== undefined)) axes[index]?.commit(value, end);
      else axes[index]?.preview(null);
    });
  };
  return {
    /** True from the press to its release. Value keys and the wheel do nothing then: the release would overwrite what
        they set (T-163). */
    dragging: (): boolean => drag.current !== null,
    handlers: {
      onPointerMove: (event: ReactPointerEvent<HTMLElement>) => {
        const state = drag.current;
        if (state === null || state.pointerId !== event.pointerId) return;
        if ((event.buttons & 1) === 0) {
          release(); // the release never arrived (e.g. outside the window)
          return;
        }
        const dx = event.clientX - state.startX;
        const dy = event.clientY - state.startY;
        const positions = state.values.map(({ position, travelPx }, index) =>
          position.move((axes[index]?.axis === "x" ? dx : -dy) / travelPx, event.shiftKey),
        );
        if (!state.moved && Math.hypot(dx, dy) < CLICK_SLOP_PX) return;
        state.moved = true;
        state.values.forEach((dragged, index) => {
          const axis = axes[index];
          const position = positions[index];
          if (axis === undefined || position === undefined) return;
          const next = dragged.position.isStart(position) ? dragged.startValue : axis.scale.toValue(position);
          if (next === dragged.value) {
            // The drag goes on with its other value: the engine must not close this gesture as idle meanwhile, which
            // would split the drag into two undo steps.
            dragged.gesture?.keepAlive(next);
            return;
          }
          dragged.value = next;
          axis.preview(next);
          dragged.gesture?.update(next);
        });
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
        abandon(state.values.map((dragged) => ({ ...dragged, value: dragged.startValue })));
        for (const axis of axes) axis.preview(null);
      },
      // Also follows every release and cancel, when the drag has ended already.
      onLostPointerCapture: (event: ReactPointerEvent<HTMLElement>) => {
        if (drag.current?.pointerId === event.pointerId) release();
      },
    },
    /** `from`: the values to start from if they are newer than the rendered ones. */
    onPointerDown: (event: ReactPointerEvent<HTMLElement>, from = axes.map(({ value }) => value)) => {
      event.stopPropagation(); // not the header's select / drag gestures
      if (event.button !== 0 || !enabled) return;
      const last = drag.current?.values;
      release(); // a drag whose release never arrived
      event.preventDefault(); // no text selection; the focus is set here
      controlRef.current?.focus();
      event.currentTarget.setPointerCapture(event.pointerId);
      drag.current = {
        pointerId: event.pointerId,
        startX: event.clientX,
        startY: event.clientY,
        moved: false,
        pressed: event.target,
        values: axes.map(({ value, scale, travelPx, live }, index) => {
          const start = last?.[index]?.value ?? from[index] ?? value;
          return {
            position: new DragPosition(scale.toPosition(start), event.shiftKey),
            travelPx: travelPx ?? (controlRef.current?.getBoundingClientRect().width || 1),
            startValue: start,
            value: start,
            live,
            gesture: live === undefined ? null : new LiveGesture(live),
          };
        }),
      };
    },
  };
}

/** The drag of a slider or knob: one value. */
export function useValueDrag(
  { enabled, ...axis }: ValueDragOptions,
  sliderRef: RefObject<HTMLElement | null>,
  onClick: (pressed: EventTarget) => void,
) {
  return useAxesDrag([axis], enabled, sliderRef, onClick);
}
