// Live control gestures (T-101): while a fader, knob, parameter slider or clip handle is dragged, its value
// is sent to the engine as it moves (so the change is audible at once), but the drag as a whole is one undo
// step. The engine does this for calls that carry `gesture {id, phase}` (schema type Gesture): "begin" and
// "update" apply the value without an undo step, "end" applies the final value and records one step from
// the value before the gesture. Updates are rate-limited (at most one every LIVE_UPDATE_INTERVAL_MS, and
// never more than one in flight); the latest value always wins, values in between are dropped.
import type { Gesture } from "@vibe-daw/schema";

/** Minimum time between two live updates of one gesture (about 30 per second). */
export const LIVE_UPDATE_INTERVAL_MS = 33;

let gestureCount = 0;
const gesturePrefix = Math.random().toString(36).slice(2, 10);

/** A new gesture id (unique on this connection; the engine scopes ids per connection). */
export function newGestureId(): string {
  gestureCount += 1;
  return `ui-${gesturePrefix}-${String(gestureCount)}`;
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

  /** Sends `value` live: now if allowed, otherwise as soon as the rate limit and the previous call allow. */
  update(value: T): void {
    if (this.finished) return;
    this.queued = { value };
    this.pump();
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

  /** Ends the gesture at `startValue` (pointer cancelled): nothing is recorded. Sends nothing if not begun. */
  cancel(startValue: T): void {
    const end = this.finish();
    if (end !== undefined) void this.send(startValue, end).catch(() => undefined);
  }

  private stop(): void {
    this.finished = true;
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
