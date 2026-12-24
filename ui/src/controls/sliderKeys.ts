// Keyboard rules shared by every slider and knob (T-055, T-161).
import type { KeyboardEvent as ReactKeyboardEvent } from "react";

export interface KeyRange {
  min: number;
  max: number;
  /** Arrow keys. */
  step: number;
  /** Arrow keys with Shift. */
  fine: number;
  /** Page Up / Page Down. */
  page: number;
}

/** True for Delete and Backspace without modifiers: they restore the default of every control. */
export function isResetKey(event: ReactKeyboardEvent): boolean {
  return (
    !event.ctrlKey && !event.metaKey && !event.altKey && (event.key === "Delete" || event.key === "Backspace")
  );
}

/** Keyboard target value of a slider key, or null if the key does not move a slider. */
export function sliderKeyValue(event: ReactKeyboardEvent, value: number, range: KeyRange): number | null {
  if (event.ctrlKey || event.metaKey || event.altKey) return null;
  const step = event.shiftKey ? range.fine : range.step;
  switch (event.key) {
    case "ArrowUp":
    case "ArrowRight":
      return Math.min(range.max, value + step);
    case "ArrowDown":
    case "ArrowLeft":
      return Math.max(range.min, value - step);
    case "PageUp":
      return Math.min(range.max, value + range.page);
    case "PageDown":
      return Math.max(range.min, value - range.page);
    case "Home":
      return range.min;
    case "End":
      return range.max;
    default:
      return null;
  }
}
