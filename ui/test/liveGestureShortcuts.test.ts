// T-107: undo/redo shortcuts do nothing while a live gesture (fader, knob, parameter slider, clip handle) is open,
// as during a breakpoint drag (T-102). Own file: the set of open gestures is module state.
import type { Gesture } from "@vibe-daw/schema";
import { beforeAll, describe, expect, it, vi } from "vitest";
import {
  GESTURE_IDLE_TIMEOUT_MS,
  LiveGesture,
  liveGestureOpen,
  swallowsShortcut,
} from "../src/engine/liveGesture";

// The tests run in Node: a minimal HTMLElement for isEditableTarget (keys aimed at text fields).
class FakeElement {
  constructor(
    readonly tagName: string,
    readonly isContentEditable = false,
  ) {}
}
beforeAll(() => {
  vi.stubGlobal("HTMLElement", FakeElement);
});

class Clock {
  time = 0;
  now = (): number => this.time;
  setTimeout = (): unknown => 0;
  clearTimeout = (): void => undefined;
}

const key = (init: Partial<KeyboardEvent>): KeyboardEvent =>
  ({ ctrlKey: false, metaKey: false, altKey: false, shiftKey: false, key: "", ...init }) as KeyboardEvent;

const undo = key({ ctrlKey: true, key: "z" });
const redo = key({ ctrlKey: true, shiftKey: true, key: "Z" });
const redoY = key({ metaKey: true, key: "y" });
const save = key({ ctrlKey: true, key: "s" });

const sender = (value: number, gesture: Gesture): Promise<number> =>
  Promise.resolve(gesture.phase === "end" ? value : 0);

describe("T-107 undo shortcuts during a live gesture", () => {
  it("are swallowed from the first gesture call until finish() or cancel(), other shortcuts are not", () => {
    const clock = new Clock();
    const fader = new LiveGesture(sender, 33, clock);
    expect(liveGestureOpen()).toBe(false);
    expect(swallowsShortcut(undo)).toBe(false); // nothing sent yet: an ordinary undo
    fader.update(-3);
    expect(liveGestureOpen()).toBe(true);
    expect(swallowsShortcut(undo)).toBe(true);
    expect(swallowsShortcut(redo)).toBe(true);
    expect(swallowsShortcut(redoY)).toBe(true);
    expect(swallowsShortcut(save)).toBe(false);
    expect(fader.finish()).toEqual({ id: fader.id, phase: "end" });
    expect(swallowsShortcut(undo)).toBe(false);

    const knob = new LiveGesture(sender, 33, clock);
    knob.update(0.5);
    expect(swallowsShortcut(undo)).toBe(true);
    knob.cancel(0);
    expect(swallowsShortcut(undo)).toBe(false);
  });

  it("are not swallowed when aimed at a text field (its native text undo)", () => {
    const clock = new Clock();
    const fader = new LiveGesture(sender, 33, clock);
    fader.update(-3);
    const inField = (target: FakeElement): KeyboardEvent => ({ ...undo, target }) as unknown as KeyboardEvent;
    expect(swallowsShortcut(inField(new FakeElement("INPUT")))).toBe(false);
    expect(swallowsShortcut(inField(new FakeElement("TEXTAREA")))).toBe(false);
    expect(swallowsShortcut(inField(new FakeElement("DIV", true)))).toBe(false);
    expect(swallowsShortcut(inField(new FakeElement("DIV")))).toBe(true); // e.g. the fader itself
    fader.finish();
  });

  it("are not swallowed for a gesture the engine has closed as idle (e.g. never finished)", () => {
    const clock = new Clock();
    const abandoned = new LiveGesture(sender, 33, clock);
    abandoned.update(1);
    expect(swallowsShortcut(undo)).toBe(true);
    clock.time += GESTURE_IDLE_TIMEOUT_MS;
    expect(liveGestureOpen()).toBe(false);
    expect(swallowsShortcut(undo)).toBe(false);
  });
});
