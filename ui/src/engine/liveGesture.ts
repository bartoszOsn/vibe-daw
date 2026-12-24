// Live control gestures (T-101): while a fader, knob, parameter slider or clip handle is dragged, its value
// is sent to the engine as it moves (so the change is audible at once), but the drag as a whole is one undo
// step. The engine does this for calls that carry `gesture {id, phase}` (schema type Gesture): "begin" and
// "update" apply the value without an undo step, "end" applies the final value and records one step from
// the value before the gesture. Updates are rate-limited (at most one every LIVE_UPDATE_INTERVAL_MS, and
// never more than one in flight); the latest value always wins, values in between are dropped.
import type { Gesture } from "@vibe-daw/schema";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import { commandForKey } from "../keyboard/projectShortcuts";

/** Minimum time between two live updates of one gesture (about 30 per second). */
export const LIVE_UPDATE_INTERVAL_MS = 33;

let gestureCount = 0;
const gesturePrefix = Math.random().toString(36).slice(2, 10);

/** A new gesture id (unique on this connection; the engine scopes ids per connection). */
export function newGestureId(): string {
  gestureCount += 1;
  return `ui-${gesturePrefix}-${String(gestureCount)}`;
}

/** The engine closes a gesture after this long without a call (commands::gestureIdleTimeout). */
export const GESTURE_IDLE_TIMEOUT_MS = 30_000;

/** How often a resting gesture is repeated while its drag goes on (keepAlive). Much shorter than the idle timeout, so
    that all gestures of a drag also become idle at nearly the same time. */
export const KEEP_ALIVE_INTERVAL_MS = 1000;

/** The gestures that have sent a call and are not finished yet. */
const openGestures = new Set<{ readonly open: boolean }>();

/**
 * True while any live gesture is open in the engine: begun, not finished or cancelled, and not idle for
 * GESTURE_IDLE_TIMEOUT_MS (the engine has closed it then; this also keeps a gesture that is never finished, e.g.
 * of a control unmounted mid-drag, from blocking the shortcuts for good).
 */
export function liveGestureOpen(): boolean {
  for (const gesture of openGestures) {
    if (gesture.open) return true;
    openGestures.delete(gesture);
  }
  return false;
}

/**
 * True for an undo/redo shortcut that must do nothing because a live gesture is open (T-107, as for a breakpoint
 * drag in T-102): the drag's undo step is not finished yet. The engine would split the gesture and undo the drag
 * so far, which the next pointer move would redo at once (an undo that seems to do nothing). After the release,
 * Ctrl+Z undoes the whole drag. Keys aimed at a text field are left alone (its own text undo; the app's
 * shortcuts ignore them anyway).
 */
export function swallowsShortcut(event: KeyboardEvent): boolean {
  if (isEditableTarget(event.target) || !liveGestureOpen()) return false;
  const command = commandForKey(event);
  return command === "undo" || command === "redo";
}

let shortcutGuardInstalled = false;

/** Captured on the window, so it runs before the app's shortcut handler (useProjectCommands), which skips keys
    whose default is prevented. Installed with the first gesture call. */
function installShortcutGuard(): void {
  if (shortcutGuardInstalled || typeof window === "undefined") return;
  shortcutGuardInstalled = true;
  window.addEventListener(
    "keydown",
    (event) => {
      if (swallowsShortcut(event)) event.preventDefault();
    },
    true,
  );
}

/** Sends one call of a gesture; the promise settles when the engine answered. */
export type GestureSender<T, R> = (value: T, gesture: Gesture) => Promise<R>;

interface Clock {
  now(): number;
  setTimeout(callback: () => void, ms: number): unknown;
  clearTimeout(handle: unknown): void;
}

const browserClock: Clock = {
  now: () => performance.now(),
  setTimeout: (callback, ms) => window.setTimeout(callback, ms),
  clearTimeout: (handle) => {
    window.clearTimeout(handle as number);
  },
};

/** One live gesture: update() while dragging, then finish() (or cancel()) once. */
export class LiveGesture<T, R> {
  readonly id = newGestureId();
  private started = false;
  private finished = false;
  private inFlight = false;
  private lastSentAt = Number.NEGATIVE_INFINITY;
  private queued: { value: T } | null = null;
  private timer: unknown = null;

  constructor(
    private readonly send: GestureSender<T, R>,
    private readonly intervalMs = LIVE_UPDATE_INTERVAL_MS,
    private readonly clock: Clock = browserClock,
  ) {}

  /** True once a call was sent: the engine then has an open gesture that the final call must close. */
  get begun(): boolean {
    return this.started;
  }

  /** True while the engine has this gesture open (see liveGestureOpen). */
  get open(): boolean {
    return this.started && !this.finished && this.clock.now() - this.lastSentAt < GESTURE_IDLE_TIMEOUT_MS;
  }

  /** Sends `value` live: now if allowed, otherwise as soon as the rate limit and the previous call allow. */
  update(value: T): void {
    if (this.finished) return;
    this.queued = { value };
    this.pump();
  }

  /**
   * Repeats `value`, the last one given to update(), if nothing was sent for KEEP_ALIVE_INTERVAL_MS. Called for a value
   * that rests while the same drag changes another one (T-163). Does nothing before the first update.
   */
  keepAlive(value: T): void {
    if (this.started && this.clock.now() - this.lastSentAt >= KEEP_ALIVE_INTERVAL_MS) this.update(value);
  }

  /**
   * Stops sending updates (a queued one is dropped) and returns the gesture to put on the final call
   * (phase "end", sent by the caller with the final value), or undefined if nothing was sent: then the final
   * call is an ordinary change without a gesture.
   */
  finish(): Gesture | undefined {
    const begun = this.started;
    this.stop();
    return begun ? { id: this.id, phase: "end" } : undefined;
  }

  /**
   * Ends the gesture at `startValue` (pointer cancelled: nothing is recorded), or at the last value when the
   * control goes away mid-drag (one undo step, as on release). Sends nothing if not begun.
   */
  cancel(startValue: T): void {
    const end = this.finish();
    if (end !== undefined) void this.send(startValue, end).catch(() => undefined);
  }

  /** Sends `value` as an update now, without the rate limit and even while a call is in flight; ends the live updates.
      Only for endTogether: the calls of a connection arrive in order, so the "end" that follows comes after it. */
  flush(value: T): void {
    const gesture: Gesture = { id: this.id, phase: "update" };
    this.stop();
    void this.send(value, gesture).catch(() => undefined);
  }

  private stop(): void {
    this.finished = true;
    openGestures.delete(this);
    this.queued = null;
    if (this.timer !== null) {
      this.clock.clearTimeout(this.timer);
      this.timer = null;
    }
  }

  private pump(): void {
    if (this.finished || this.inFlight || this.queued === null || this.timer !== null) return;
    const wait = this.lastSentAt + this.intervalMs - this.clock.now();
    if (wait > 0) {
      this.timer = this.clock.setTimeout(() => {
        this.timer = null;
        this.pump();
      }, wait);
      return;
    }
    const { value } = this.queued;
    this.queued = null;
    const phase = this.started ? "update" : "begin";
    this.started = true;
    openGestures.add(this);
    installShortcutGuard();
    this.inFlight = true;
    this.lastSentAt = this.clock.now();
    // Failures of live calls are not reported: the "end" call carries the same value and reports its error.
    void this.send(value, { id: this.id, phase })
      .catch(() => undefined)
      .finally(() => {
        this.inFlight = false;
        this.pump();
      });
  }
}

/** One of several values that a single drag changes: its gesture and the value it ends at. */
export interface GestureEnd<T> {
  gesture: LiveGesture<T, unknown>;
  value: T;
}

/**
 * Ends the gestures of one drag that changes several values (T-163, e.g. frequency and gain of an EQ point) so that
 * the engine records them as one undo step. Returns the gesture for each final call, as LiveGesture.finish does; the
 * caller sends these calls at once, one after another, each with its `value`.
 *
 * It uses the engine's rule for overlapping gestures (T-102, T-107): the first "end" that arrives while others are
 * open records the changes of all of them so far as one step. So every value must have its final state before that
 * "end", which the extra updates see to; the "end" calls then find nothing more to record. The rule is pinned by the
 * unit test "T-163 AC2 two gestures ..." in tests/unit/GestureTests.cpp.
 */
export function endTogether<T>(ends: readonly GestureEnd<T>[]): (Gesture | undefined)[] {
  const open = ends.filter(({ gesture }) => gesture.begun);
  if (open.length > 1) for (const { gesture, value } of open) gesture.flush(value);
  return ends.map(({ gesture }) => gesture.finish());
}
