// T-165: keys that wait for the engine's answer (useKeysInTurn), rendered by the real React. The component draws nothing,
// so an object with the few members React asks of its container stands in for the DOM.
import { type KeyboardEvent as ReactKeyboardEvent, createElement, useLayoutEffect, useState } from "react";
import { createRoot, type Root } from "react-dom/client";
import { flushSync } from "react-dom";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { MAX_WAITING_KEYS, useKeysInTurn } from "../src/controls/useKeysInTurn";

function containerStandIn(): Element {
  const listeners = { addEventListener: () => undefined, removeEventListener: () => undefined };
  const document = { ...listeners, nodeType: 9, activeElement: null };
  return {
    ...listeners,
    nodeType: 1,
    nodeName: "DIV",
    tagName: "DIV",
    namespaceURI: "http://www.w3.org/1999/xhtml",
    ownerDocument: document,
    textContent: "",
  } as unknown as Element;
}

describe("T-165 keys before the engine's answer", () => {
  let root: Root;
  let errors: unknown[];
  let press: (event: ReactKeyboardEvent) => void;
  let leave: () => void;
  /** What each handled key was and the value it counted from. */
  let handled: [key: string, from: number][];

  /** Each handled key adds 1 to the value, which the control shows at once, as useParameterControl does. */
  function Control({ outdated }: { outdated: boolean }) {
    const [value, setValue] = useState(0);
    const { onKey, onBlur } = useKeysInTurn(outdated, ({ key }) => {
      handled.push([key, value]);
      setValue(value + 1);
    });
    useLayoutEffect(() => {
      press = (event) => flushSync(() => onKey(event)); // rendered before the next event, as after a real key press
      leave = onBlur;
    });
    return null;
  }
  const show = (outdated: boolean): void =>
    flushSync(() => root.render(createElement(Control, { outdated })));
  const key = (name: string, repeat = false) => ({ key: name, repeat }) as ReactKeyboardEvent;
  const settle = () => new Promise((resolve) => setTimeout(resolve, 100));

  beforeEach(() => {
    vi.stubGlobal("window", { event: undefined, HTMLIFrameElement: EventTarget });
    errors = [];
    handled = [];
    root = createRoot(containerStandIn(), { onUncaughtError: (error) => errors.push(error) });
  });
  afterEach(async () => {
    root.unmount();
    await settle();
    vi.unstubAllGlobals();
  });

  it("handles a key at once while the value is up to date, repeats too", () => {
    show(false);
    press(key("a"));
    expect(handled).toEqual([["a", 0]]);
    press(key("a", true));
    expect(handled).toEqual([
      ["a", 0],
      ["a", 1],
    ]);
  });

  it("survives far more than 50 waiting keys and keeps only the first few", async () => {
    show(true);
    for (let i = 0; i < 200; i += 1) press(key(String(i)));
    expect(handled).toEqual([]);
    show(false);
    await settle();
    expect(errors).toEqual([]);
    expect(handled).toEqual(Array.from({ length: MAX_WAITING_KEYS }, (_, i) => [String(i), i]));
  });

  it("does not keep the repeats of a held key", async () => {
    show(true);
    press(key("a"));
    for (let i = 0; i < 100; i += 1) press(key("a", true));
    press(key("b"));
    show(false);
    await settle();
    expect(errors).toEqual([]);
    expect(handled).toEqual([
      ["a", 0],
      ["b", 1],
    ]);
  });

  it("handles each waiting key in a task of its own, and later presses after them", async () => {
    show(true);
    press(key("a"));
    press(key("b"));
    show(false);
    expect(handled).toEqual([]); // not within the render
    press(key("c"));
    press(key("c", true));
    await settle();
    expect(handled).toEqual([
      ["a", 0],
      ["b", 1],
      ["c", 2],
    ]);
  });

  it("waits again when a waiting key makes the value outdated, and drops the keys of a removed control", async () => {
    show(true);
    press(key("a"));
    press(key("b"));
    show(false);
    show(true);
    await settle();
    expect(handled).toEqual([]);
    show(false);
    root.unmount();
    await settle();
    expect(handled).toEqual([]);
  });

  it("T-167 drops the waiting keys when the control loses the focus, and handles later ones", async () => {
    show(true);
    press(key("Enter"));
    press(key("a"));
    leave();
    show(false);
    await settle();
    expect(handled).toEqual([]);
    press(key("b"));
    expect(handled).toEqual([["b", 0]]);
    // Also between two waiting keys.
    show(true);
    press(key("c"));
    show(false);
    leave();
    await settle();
    expect(handled).toEqual([["b", 0]]);
  });
});
