// T-101: live gesture calls from the UI (rate limit, latest value wins, phases).
import type { Gesture } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import {
  endTogether,
  GESTURE_IDLE_TIMEOUT_MS,
  KEEP_ALIVE_INTERVAL_MS,
  LIVE_UPDATE_INTERVAL_MS,
  LiveGesture,
  newGestureId,
} from "../src/engine/liveGesture";

/** A manual clock: time only moves with advance(), which runs due timers. */
class FakeClock {
  time = 0;
  private timers: { at: number; callback: () => void; handle: number }[] = [];
  private next = 1;
  now = (): number => this.time;
  setTimeout = (callback: () => void, ms: number): unknown => {
    const handle = this.next++;
    this.timers.push({ at: this.time + ms, callback, handle });
    return handle;
  };
  clearTimeout = (handle: unknown): void => {
    this.timers = this.timers.filter((timer) => timer.handle !== handle);
  };
  async advance(ms: number): Promise<void> {
    this.time += ms;
    const due = this.timers.filter((timer) => timer.at <= this.time);
    this.timers = this.timers.filter((timer) => timer.at > this.time);
    for (const timer of due) timer.callback();
    await flush();
  }
}

const flush = async (): Promise<void> => {
  for (let i = 0; i < 5; i += 1) await Promise.resolve();
};

interface Sent {
  value: number;
  gesture: Gesture;
}

/** A sender whose calls stay in flight until answer() is called. */
function engine() {
  const sent: Sent[] = [];
  const pending: (() => void)[] = [];
  return {
    sent,
    send: (value: number, gesture: Gesture): Promise<number> => {
      sent.push({ value, gesture });
      return new Promise((resolve) => pending.push(() => resolve(value)));
    },
    answer: async (): Promise<void> => {
      pending.shift()?.();
      await flush();
    },
  };
}

describe("T-101 live gestures", () => {
  it("gives every gesture a new id", () => {
    expect(newGestureId()).not.toBe(newGestureId());
  });

  it("sends the first value at once as begin, later ones as update, at most one in flight", async () => {
    const clock = new FakeClock();
    const e = engine();
    const gesture = new LiveGesture(e.send, LIVE_UPDATE_INTERVAL_MS, clock);
    expect(gesture.begun).toBe(false);
    gesture.update(-1);
    expect(e.sent).toEqual([{ value: -1, gesture: { id: gesture.id, phase: "begin" } }]);
    expect(gesture.begun).toBe(true);

    // In flight: nothing more is sent, the latest value wins.
    gesture.update(-2);
    gesture.update(-3);
    await clock.advance(100);
    expect(e.sent).toHaveLength(1);
    await e.answer();
    expect(e.sent[1]).toEqual({ value: -3, gesture: { id: gesture.id, phase: "update" } });
  });

  it("sends at most one update per interval (about 30 per second)", async () => {
    const clock = new FakeClock();
    const e = engine();
    const gesture = new LiveGesture(e.send, LIVE_UPDATE_INTERVAL_MS, clock);
    gesture.update(1);
    await e.answer(); // answered at once: the rate limit alone holds the next value back
    gesture.update(2);
    gesture.update(3);
    expect(e.sent).toHaveLength(1);
    await clock.advance(LIVE_UPDATE_INTERVAL_MS - 1);
    expect(e.sent).toHaveLength(1);
    await clock.advance(1);
    expect(e.sent.map((s) => s.value)).toEqual([1, 3]);

    // 1 second of moves every 5 ms with instant answers: about 30 calls.
    for (let t = 0; t < 1000; t += 5) {
      gesture.update(t);
      await e.answer();
      await clock.advance(5);
    }
    expect(e.sent.length).toBeLessThanOrEqual(2 + Math.ceil(1000 / LIVE_UPDATE_INTERVAL_MS));
    expect(e.sent.length).toBeGreaterThan(20);
  });

  it("finish() stops updates and returns the end gesture only if a call was sent", async () => {
    const clock = new FakeClock();
    const e = engine();
    const idle = new LiveGesture(e.send, LIVE_UPDATE_INTERVAL_MS, clock);
    expect(idle.finish()).toBeUndefined();

    const gesture = new LiveGesture(e.send, LIVE_UPDATE_INTERVAL_MS, clock);
    gesture.update(5);
    gesture.update(6); // queued behind the call in flight
    expect(gesture.finish()).toEqual({ id: gesture.id, phase: "end" });
    await e.answer();
    await clock.advance(100);
    gesture.update(7);
    expect(e.sent.map((s) => s.value)).toEqual([5]); // the queued and later values are dropped
  });

  it("cancel() ends a begun gesture at its start value", async () => {
    const clock = new FakeClock();
    const e = engine();
    const gesture = new LiveGesture(e.send, LIVE_UPDATE_INTERVAL_MS, clock);
    gesture.update(-10);
    gesture.cancel(0);
    expect(e.sent[1]).toEqual({ value: 0, gesture: { id: gesture.id, phase: "end" } });

    const idle = new LiveGesture(e.send, LIVE_UPDATE_INTERVAL_MS, clock);
    idle.cancel(0);
    expect(e.sent).toHaveLength(2);
  });

  it("keeps going after a failed call", async () => {
    const clock = new FakeClock();
    const sent: number[] = [];
    const gesture = new LiveGesture(
      (value: number) => {
        sent.push(value);
        return Promise.reject(new Error("refused"));
      },
      LIVE_UPDATE_INTERVAL_MS,
      clock,
    );
    gesture.update(1);
    await flush();
    gesture.update(2);
    await clock.advance(LIVE_UPDATE_INTERVAL_MS);
    expect(sent).toEqual([1, 2]);
  });
});

describe("T-163 one drag that changes several values", () => {
  it("brings every value to its end before the first gesture ends", async () => {
    const [a, b] = [engine(), engine()];
    const clock = new FakeClock();
    const x = new LiveGesture(a.send, LIVE_UPDATE_INTERVAL_MS, clock);
    const y = new LiveGesture(b.send, LIVE_UPDATE_INTERVAL_MS, clock);
    x.update(1);
    y.update(10);
    x.update(2); // queued: its value has not been sent
    const ends = endTogether([
      { gesture: x, value: 3 },
      { gesture: y, value: 10 },
    ]);
    expect(ends).toEqual([
      { id: x.id, phase: "end" },
      { id: y.id, phase: "end" },
    ]);
    const updated = (value: number, id: string) => ({ value, gesture: { id, phase: "update" } });
    expect(a.sent.slice(1)).toEqual([updated(3, x.id)]);
    expect(b.sent.slice(1)).toEqual([updated(10, y.id)]);
    await a.answer();
    await clock.advance(1000);
    expect(a.sent).toHaveLength(2); // nothing after the end
  });

  it("keeps the gesture of a resting value open while the drag goes on for longer than the idle timeout", async () => {
    const [a, b, c] = [engine(), engine(), engine()];
    const clock = new FakeClock();
    const x = new LiveGesture(a.send, LIVE_UPDATE_INTERVAL_MS, clock);
    const y = new LiveGesture(b.send, LIVE_UPDATE_INTERVAL_MS, clock);
    const untouched = new LiveGesture(c.send, LIVE_UPDATE_INTERVAL_MS, clock);
    y.update(10);
    await b.answer();
    const sentAt = [clock.time];
    for (let i = 0; clock.time < 2 * GESTURE_IDLE_TIMEOUT_MS; i += 1) {
      x.update(i);
      y.keepAlive(10);
      untouched.keepAlive(0);
      if (b.sent.length > sentAt.length) sentAt.push(clock.time);
      await a.answer();
      await b.answer();
      await clock.advance(100);
    }
    const pauses = sentAt.slice(1).map((time, index) => time - (sentAt[index] ?? 0));
    expect(Math.max(...pauses)).toBeLessThanOrEqual(KEEP_ALIVE_INTERVAL_MS + 100);
    expect(clock.time - (sentAt[sentAt.length - 1] ?? 0)).toBeLessThanOrEqual(KEEP_ALIVE_INTERVAL_MS + 100);
    expect(b.sent.slice(1)).toEqual(
      b.sent.slice(1).map(() => ({ value: 10, gesture: { id: y.id, phase: "update" } })),
    );
    expect(b.sent.length).toBeLessThanOrEqual(1 + clock.time / KEEP_ALIVE_INTERVAL_MS);
    expect(c.sent).toEqual([]); // a value that was never moved has no gesture
    y.finish();
    await clock.advance(KEEP_ALIVE_INTERVAL_MS);
    const { length } = b.sent;
    y.keepAlive(10);
    expect(b.sent).toHaveLength(length);
  });

  it("sends nothing extra when only one value changed", () => {
    const [a, b] = [engine(), engine()];
    const x = new LiveGesture(a.send);
    const y = new LiveGesture(b.send);
    x.update(1);
    const ends = endTogether([
      { gesture: x, value: 1 },
      { gesture: y, value: 0 },
    ]);
    expect(ends).toEqual([{ id: x.id, phase: "end" }, undefined]);
    expect([a.sent.length, b.sent.length]).toEqual([1, 0]);
  });
});
