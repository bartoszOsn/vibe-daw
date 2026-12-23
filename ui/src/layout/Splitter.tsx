// Draggable, keyboard-accessible splitter between two panels (WAI-ARIA "window splitter" pattern).
// The value is the size of the controlled panel in CSS px.
import { type KeyboardEvent, type PointerEvent, useRef } from "react";
import { clamp } from "./layoutState";

export interface SplitterProps {
  /**
   * "vertical": a vertical bar between side-by-side panels (drag left/right);
   * "horizontal": a horizontal bar between stacked panels (drag up/down).
   */
  orientation: "vertical" | "horizontal";
  label: string;
  /** id of the panel whose size this splitter controls. */
  controls: string;
  testId: string;
  value: number;
  min: number;
  max: number;
  /** +1 if moving the pointer right/down grows the panel, -1 if it shrinks it. */
  direction: 1 | -1;
  onChange: (value: number) => void;
  /** Enter collapses the controlled panel. */
  onCollapse: () => void;
}

/** Keyboard step in px; with Shift the step is 5x larger. */
const KEY_STEP = 10;

export function Splitter(props: SplitterProps) {
  const { orientation, value, min, max, direction, onChange } = props;
  const drag = useRef<{ pointerId: number; start: number; startValue: number } | null>(null);
  const coordinate = (event: PointerEvent): number =>
    orientation === "vertical" ? event.clientX : event.clientY;

  const onPointerDown = (event: PointerEvent<HTMLDivElement>): void => {
    if (event.button !== 0) return;
    event.preventDefault(); // no text selection while dragging
    event.currentTarget.setPointerCapture(event.pointerId);
    event.currentTarget.focus();
    drag.current = { pointerId: event.pointerId, start: coordinate(event), startValue: value };
  };

  const onPointerMove = (event: PointerEvent<HTMLDivElement>): void => {
    const active = drag.current;
    if (active?.pointerId !== event.pointerId) return;
    const next = clamp(active.startValue + direction * (coordinate(event) - active.start), min, max);
    if (next !== value) onChange(Math.round(next));
  };

  const endDrag = (event: PointerEvent<HTMLDivElement>): void => {
    if (drag.current?.pointerId !== event.pointerId) return;
    drag.current = null;
    if (event.currentTarget.hasPointerCapture(event.pointerId)) {
      event.currentTarget.releasePointerCapture(event.pointerId);
    }
  };

  const onKeyDown = (event: KeyboardEvent<HTMLDivElement>): void => {
    const step = event.shiftKey ? KEY_STEP * 5 : KEY_STEP;
    // Arrow keys move the splitter bar; growing the panel depends on which side it is on.
    const forward = orientation === "vertical" ? "ArrowRight" : "ArrowDown";
    const backward = orientation === "vertical" ? "ArrowLeft" : "ArrowUp";
    let next: number;
    switch (event.key) {
      case forward:
        next = value + direction * step;
        break;
      case backward:
        next = value - direction * step;
        break;
      case "Home":
        next = min;
        break;
      case "End":
        next = max;
        break;
      case "Enter":
        event.preventDefault();
        props.onCollapse();
        return;
      default:
        return;
    }
    event.preventDefault();
    onChange(Math.round(clamp(next, min, max)));
  };

  return (
    <div
      className={`splitter splitter-${orientation}`}
      role="separator"
      aria-orientation={orientation}
      aria-label={props.label}
      aria-controls={props.controls}
      aria-valuenow={value}
      aria-valuemin={min}
      aria-valuemax={Math.max(min, max)}
      tabIndex={0}
      data-testid={props.testId}
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={endDrag}
      onPointerCancel={endDrag}
      onKeyDown={onKeyDown}
    />
  );
}
