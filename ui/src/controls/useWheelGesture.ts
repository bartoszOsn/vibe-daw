// Mouse wheel on a slider (T-054, T-101): it changes the value while the slider has the focus (otherwise the wheel
// scrolls the list around it), live like a drag; the gesture ends, as one undo step, when the wheel rests.
import type { Gesture } from "@vibe-daw/schema";
import { type RefObject, useEffect, useRef } from "react";
import { type GestureSender, LiveGesture } from "../engine/liveGesture";

/** A wheel gesture ends (and is sent) after the wheel rested this long. */
const WHEEL_IDLE_MS = 300;

export interface WheelOptions {
  value: number;
  enabled: boolean;
  /** The value one notch up (1) or down (-1) from `from`; absent: the wheel does nothing. */
  step?: ((from: number, direction: 1 | -1, fine: boolean) => number) | undefined;
  preview: (value: number | null) => void;
  commit: (value: number, gesture?: Gesture) => void;
  live?: GestureSender<number, unknown> | undefined;
}

interface WheelState {
  start: number;
  value: number;
  timer: number;
  gesture: LiveGesture<number, unknown> | null;
}

export function useWheelGesture(ref: RefObject<HTMLElement | null>, options: WheelOptions): void {
  const latest = useRef(options);
  useEffect(() => {
    latest.current = options;
  });
  useEffect(() => {
    const element = ref.current;
    if (element === null) return;
    let wheel: WheelState | null = null;
    const finish = (): void => {
      if (wheel === null) return;
      const { start, value, timer, gesture } = wheel;
      window.clearTimeout(timer);
      wheel = null;
      // Compared with the value the gesture started from (the shown value is the preview); a started live gesture
      // is always ended.
      const end = gesture?.finish();
      if (value !== start || end !== undefined) latest.current.commit(value, end);
      else latest.current.preview(null);
    };
    const onWheel = (event: WheelEvent): void => {
      const { enabled, step, value: shown, preview, live } = latest.current;
      if (!enabled || step === undefined || document.activeElement !== element || event.deltaY === 0) return;
      event.preventDefault();
      const from = wheel?.value ?? shown;
      const value = step(from, event.deltaY < 0 ? 1 : -1, event.shiftKey);
      const gesture =
        wheel !== null
          ? wheel.gesture
          : live === undefined
            ? null
            : new LiveGesture<number, unknown>(
                (n, g) => latest.current.live?.(n, g) ?? Promise.resolve(null),
              );
      if (wheel !== null) window.clearTimeout(wheel.timer);
      wheel = {
        start: wheel?.start ?? shown,
        value,
        timer: window.setTimeout(finish, WHEEL_IDLE_MS),
        gesture,
      };
      preview(value);
      if (value !== from) gesture?.update(value);
    };
    // A native listener, because React's wheel listener is passive.
    element.addEventListener("wheel", onWheel, { passive: false });
    element.addEventListener("blur", finish);
    return () => {
      element.removeEventListener("wheel", onWheel);
      element.removeEventListener("blur", finish);
      finish();
    };
  }, [ref]);
}
