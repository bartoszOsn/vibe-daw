// Keys that change a value step by step (T-165). A step counts from the shown value, and right after a change made in
// another unit (a graph's point sets Hz, the number next to it a position) that is still the old one until the engine
// has answered. Such keys wait for it, in their order, instead of counting from the old value.
import { type KeyboardEvent as ReactKeyboardEvent, useLayoutEffect, useReducer, useRef } from "react";

/**
 * Returns a function that handles a key now, or as soon as a value that is no longer `outdated` is rendered. `handle` is
 * always that of the newest render, so each key counts from what the one before it has set.
 */
export function useKeysInTurn(
  outdated: boolean,
  handle: (event: ReactKeyboardEvent) => void,
): (event: ReactKeyboardEvent) => void {
  const waiting = useRef<ReactKeyboardEvent[]>([]);
  const [, renderAgain] = useReducer((count: number) => count + 1, 0);
  useLayoutEffect(() => {
    if (outdated) return;
    const next = waiting.current.shift();
    if (next === undefined) return;
    handle(next);
    renderAgain(); // for the next one, also if this one has changed nothing
  });
  return (event) => {
    if (outdated) waiting.current.push(event);
    else handle(event);
  };
}
