// Time axes of the device graphs (T-165): they start at 0 and are as long as what they show needs, in fixed lengths, so
// that the graph seldom rescales. All times in ms.
import { useState } from "react";
import { type GraphAxis, type GraphTick, linearAxis, roundToStep } from "./graphAxis";

/** "250 ms", "333.3 ms", "1.28 s". */
export function formatTime(ms: number): string {
  if (ms >= 1000) return `${String(Number((ms / 1000).toPrecision(3)))} s`;
  return `${String(roundToStep(ms, 0.1))} ms`;
}

/** Labelled lines at 1, 2 or 5 times a power of ten, at most five. */
function timeTicks(length: number): GraphTick[] {
  const decade = 10 ** Math.floor(Math.log10(length / 5));
  const step = ([1, 2, 5, 10].find((factor) => (factor * decade * 5) / length >= 0.999) ?? 10) * decade;
  const ticks: GraphTick[] = [];
  for (let index = 0; index * step < length * 0.99; index += 1) {
    ticks.push({ value: index * step, label: index === 0 ? "0" : formatTime(index * step) });
  }
  return ticks;
}

export function timeAxis(length: number, ticks: readonly GraphTick[] = timeTicks(length)): GraphAxis {
  return linearAxis(0, length, ticks);
}

/**
 * The first of `lengths` that holds `needed`. While a point is dragged (`onDrag` of its GraphPoint) it stays as it was,
 * so that the point remains under the pointer.
 */
export function useAxisLength(
  needed: number,
  lengths: readonly number[],
): { length: number; onDrag: (dragging: boolean) => void } {
  const [held, setHeld] = useState<number | null>(null);
  const fitting = lengths.find((length) => length >= needed) ?? lengths[lengths.length - 1] ?? needed;
  return { length: held ?? fitting, onDrag: (dragging) => setHeld(dragging ? (held ?? fitting) : null) };
}
