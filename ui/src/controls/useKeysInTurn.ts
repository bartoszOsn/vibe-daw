// Keys that change a value step by step (T-165). A step counts from the shown value, and right after a change made in
// another unit (a graph's point sets Hz, the number next to it a position) that is still the old one until the engine
// has answered. Such keys wait for it, in their order, instead of counting from the old value.
// Only a few separate presses wait. The repeats of a held key do not: they would run on after its release.
// When the control loses the focus, they are dropped (T-167): the user is somewhere else by then, and an Enter would take
// the focus back from there.
// Undo and redo wait behind them (T-166): sent at once they would undo the step before the one the user saw last.
import { type KeyboardEvent as ReactKeyboardEvent, useLayoutEffect, useReducer, useRef } from "react";
import { flushSync } from "react-dom";
import { commandForKey } from "../keyboard/projectShortcuts";

/** More presses than one makes while an answer takes its normal time; further ones are ignored. */
export const MAX_WAITING_KEYS = 8;

function pressAgain({ nativeEvent, target }: ReactKeyboardEvent): void {
  const { key, code, ctrlKey, metaKey, shiftKey } = nativeEvent;
  const init = { key, code, ctrlKey, metaKey, shiftKey, bubbles: true, cancelable: true };
  target.dispatchEvent(new KeyboardEvent("keydown", init));
}

/**
 * `onKey` handles a key now, or soon after a value that is no longer `outdated` is rendered. `handle` is always that of
 * the newest render, so each key counts from what the one before it has set. `onBlur` belongs on the element that takes
 * the keys. `holdShortcut` gets every key press first; true means that it was undo or redo and now waits for its turn.
 * It then is a new key press on the same element, so the app handles it as always.
 */
export function useKeysInTurn(
  outdated: boolean,
  handle: (event: ReactKeyboardEvent) => void,
): {
  onKey: (event: ReactKeyboardEvent) => void;
  holdShortcut: (event: ReactKeyboardEvent) => boolean;
  onBlur: () => void;
} {
  const waiting = useRef<{ event: ReactKeyboardEvent; shortcut: boolean }[]>([]);
  const replaying = useRef(false);
  const [, renderAgain] = useReducer((count: number) => count + 1, 0);
  useLayoutEffect(() => {
    if (outdated || waiting.current.length === 0) return;
    // One key per task, rendered at its end like a key press: from here it would be a nested render, and React allows
    // only 50 of them.
    const timer = setTimeout(() => {
      const next = waiting.current.shift();
      if (next === undefined) return;
      if (next.shortcut) {
        replaying.current = true;
        pressAgain(next.event);
        replaying.current = false;
      }
      flushSync(() => {
        if (!next.shortcut) handle(next.event);
        renderAgain(); // for the next one, also if this one has changed nothing
      });
    });
    return () => clearTimeout(timer);
  });
  const wait = (event: ReactKeyboardEvent, shortcut: boolean): void => {
    if (!event.repeat && waiting.current.length < MAX_WAITING_KEYS) waiting.current.push({ event, shortcut });
  };
  return {
    onKey: (event) => {
      if (!outdated && waiting.current.length === 0) handle(event);
      else wait(event, false);
    },
    holdShortcut: (event) => {
      if (waiting.current.length === 0 || replaying.current || event.defaultPrevented) return false;
      const command = commandForKey(event.nativeEvent);
      if (command !== "undo" && command !== "redo") return false;
      event.preventDefault(); // the app's handler then leaves it alone
      wait(event, true);
      return true;
    },
    onBlur: () => {
      waiting.current = [];
    },
  };
}
