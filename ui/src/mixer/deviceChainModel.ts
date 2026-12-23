// Device chain view model (T-053): where a dragged device lands and where the drop marker goes. Pure
// functions over the devices' horizontal positions, shared by pointer dragging and the keyboard.

/** Horizontal extent of a device in the chain (client px). */
export interface DeviceBox {
  left: number;
  width: number;
}

/**
 * The device.move index for a device at `from` dropped at `clientX`: the gap between devices nearest to
 * the pointer (counted by device centres), minus one if that gap is behind the device's own position,
 * clamped to `firstMovable` (1 when a MIDI track's instrument must stay first) and the last index.
 */
export function reorderTarget(
  boxes: readonly DeviceBox[],
  from: number,
  clientX: number,
  firstMovable: number,
): number {
  let gap = 0;
  for (const box of boxes) {
    if (clientX > box.left + box.width / 2) gap++;
  }
  const target = gap > from ? gap - 1 : gap;
  return Math.max(firstMovable, Math.min(target, boxes.length - 1));
}

/** Where the drop marker goes: on the left edge of device `index` ("before") or its right edge ("after"). */
export interface ReorderMarker {
  index: number;
  edge: "before" | "after";
}

/** The marker for moving the device at `from` to `target`; null when it would stay where it is. */
export function reorderMarker(from: number, target: number): ReorderMarker | null {
  if (target === from) return null;
  return target < from ? { index: target, edge: "before" } : { index: target, edge: "after" };
}

/** The index Alt+ArrowLeft / Alt+ArrowRight moves the device at `from` to, or null if it cannot move. */
export function keyboardTarget(
  from: number,
  direction: -1 | 1,
  count: number,
  firstMovable: number,
): number | null {
  if (from < firstMovable) return null;
  const target = from + direction;
  return target < firstMovable || target >= count ? null : target;
}
