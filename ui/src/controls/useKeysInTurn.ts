// Keys that change a value step by step (T-165). A step counts from the shown value, and right after a change made in
// another unit (a graph's point sets Hz, the number next to it a position) that is still the old one until the engine
// has answered. Such keys wait for it, in their order, instead of counting from the old value.
// Only a few separate presses wait. The repeats of a held key do not: they would run on after its release.
// When the control loses the focus, they are dropped (T-167): the user is somewhere else by then, and an Enter would take
// the focus back from there.
import { type KeyboardEvent as ReactKeyboardEvent, useLayoutEffect, useReducer, useRef } from "react";
import { flushSync } from "react-dom";

/** More presses than one makes while an answer takes its normal time; further ones are ignored. */
export const MAX_WAITING_KEYS = 8;

/**
 * `onKey` handles a key now, or soon after a value that is no longer `outdated` is rendered. `handle` is always that of
 * the newest render, so each key counts from what the one before it has set. `onBlur` belongs on the element that takes
 * the keys.
 */
export function useKeysInTurn(
  outdated: boolean,
  handle: (event: ReactKeyboardEvent) => void,
): { onKey: (event: ReactKeyboardEvent) => void; onBlur: () => void } {
  const waiting = useRef<ReactKeyboardEvent[]>([]);
  const [, renderAgain] = useReducer((count: number) => count + 1, 0);
  useLayoutEffect(() => {
    if (outdated || waiting.current.length === 0) return;
    // One key per task, rendered at its end like a key press: from here it would be a nested render, and React allows
    // only 50 of them.
    const timer = setTimeout(() => {
      const next = waiting.current.shift();
      if (next === undefined) return;
      flushSync(() => {
        handle(next);
        renderAgain(); // for the next one, also if this one has changed nothing
      });
    });
    return () => clearTimeout(timer);
  });
  return {
    onKey: (event) => {
      if (!outdated && waiting.current.length === 0) handle(event);
      else if (!event.repeat && waiting.current.length < MAX_WAITING_KEYS) waiting.current.push(event);
    },
    onBlur: () => {
      waiting.current = [];
    },
  };
}
