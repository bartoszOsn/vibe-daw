// T-055: mixer scales (fader curve, readouts, meter scale) and the level meter's own decay.
import { describe, expect, it } from "vitest";
import { decayedLevel, METER_DECAY_DB_PER_S, METER_STALE_MS, MeterStore } from "../src/mixer/meterStore";
import {
  describePan,
  formatPan,
  formatVolumeDb,
  meterFraction,
  positionToVolumeDb,
  returnLabel,
  roundPan,
  volumeDbToPosition,
} from "../src/mixer/mixerScale";
import { SnapshotClock } from "../src/mixer/snapshotClock";
import { parseLayout } from "../src/layout/layoutState";

describe("T-055 volume fader curve", () => {
  it("maps the ends to -inf and +6 dB and round-trips in between", () => {
    expect(volumeDbToPosition(-100)).toBe(0);
    expect(volumeDbToPosition(6)).toBe(1);
    expect(positionToVolumeDb(0)).toBe(-100);
    expect(positionToVolumeDb(1)).toBe(6);
    for (const db of [-60, -24, -12, -6, 0, 3])
      expect(positionToVolumeDb(volumeDbToPosition(db))).toBeCloseTo(db, 9);
    expect(volumeDbToPosition(-12)).toBeCloseTo(0.5, 2);
  });

  it("is monotonic", () => {
    let previous = -Infinity;
    for (let p = 0; p <= 1; p += 0.01) {
      const db = positionToVolumeDb(p);
      expect(db).toBeGreaterThanOrEqual(previous);
      previous = db;
    }
  });
});

describe("T-055 readouts", () => {
  it("formats volume in dB with -inf at the minimum", () => {
    expect(formatVolumeDb(0)).toBe("0.0 dB");
    expect(formatVolumeDb(-0.04)).toBe("0.0 dB");
    expect(formatVolumeDb(-6.02)).toBe("-6.0 dB");
    expect(formatVolumeDb(3)).toBe("+3.0 dB");
    expect(formatVolumeDb(-100)).toBe("-inf dB");
  });

  it("formats pan like Ableton (50L..C..50R)", () => {
    expect(formatPan(0)).toBe("C");
    expect(formatPan(-1)).toBe("50L");
    expect(formatPan(0.5)).toBe("25R");
    expect(describePan(-0.5)).toBe("25 left");
    expect(describePan(0)).toBe("centre");
    expect(roundPan(-0.0001)).toBe(0);
    expect(Object.is(roundPan(-0.001), -0)).toBe(false);
  });
});

describe("T-055 level meter", () => {
  it("scales -60..+6 dBFS to the bar height and treats -160 as empty", () => {
    expect(meterFraction(-160)).toBe(0);
    expect(meterFraction(-60)).toBe(0);
    expect(meterFraction(6)).toBe(1);
    expect(meterFraction(-27)).toBeCloseTo(0.5, 9);
  });

  it("rises at once and falls at its own rate", () => {
    expect(decayedLevel(-60, -6, 16)).toBe(-6);
    expect(decayedLevel(-6, -160, 500)).toBeCloseTo(-6 - METER_DECAY_DB_PER_S / 2, 9);
    expect(decayedLevel(-6, -10, 1000)).toBe(-10);
  });

  it("reads silence for unknown tracks and once messages stop (no message after stop)", () => {
    const store = new MeterStore();
    let notified = 0;
    store.subscribe(() => notified++);
    const channel = (db: number) => ({ peakDb: db, rmsDb: db - 3 });
    store.update(
      {
        tracks: [{ trackId: "t1", peakDb: -3, rmsDb: -6, channels: [channel(-3), channel(-9)] }],
        master: { peakDb: -3, rmsDb: -6, channels: [channel(-3), channel(-3)] },
      },
      1000,
    );
    expect(notified).toBe(1);
    expect(store.trackLevels("t1", 1010)).toEqual([-3, -9]);
    expect(store.trackLevels("t2", 1010)).toEqual([-160, -160]);
    expect(store.trackLevels("t1", 1000 + METER_STALE_MS + 1)).toEqual([-160, -160]);
  });
});

describe("T-055 snapshot clock", () => {
  // Minimal stand-ins: the clock only looks at the identity of each project's track, clip and master objects.
  const snapshot = (volumeDb: number) => ({
    tracks: [{ id: "t1", volumeDb, clips: [{ id: "c1", gainDb: volumeDb }] }],
    master: { id: "master" },
  });

  it("orders track snapshots by when their project.changed was received", () => {
    const clock = new SnapshotClock();
    const first = snapshot(-1);
    const second = snapshot(0);
    clock.received(first as never);
    const answeredAt = clock.now();
    clock.received(second as never);
    expect(clock.isNewer(first.tracks[0] as object, answeredAt)).toBe(false);
    expect(clock.isNewer(second.tracks[0] as object, answeredAt)).toBe(true);
    // T-101: clip objects are ordered the same way (audio clip gain and fade handles).
    expect(clock.isNewer(first.tracks[0]?.clips[0] as object, answeredAt)).toBe(false);
    expect(clock.isNewer(second.tracks[0]?.clips[0] as object, answeredAt)).toBe(true);
  });

  it("does not know snapshots from project.get and counts notifications without a project", () => {
    const clock = new SnapshotClock();
    clock.received(undefined);
    expect(clock.now()).toBe(1);
    expect(clock.isNewer({ id: "t1" }, 0)).toBeNull();
  });
});

describe("T-055 meter store index", () => {
  it("looks tracks up by id and drops tracks missing from the newest message", () => {
    const store = new MeterStore();
    const channel = (db: number) => ({ peakDb: db, rmsDb: db - 3 });
    const master = { peakDb: -3, rmsDb: -6, channels: [channel(-3), channel(-3)] };
    store.update(
      {
        tracks: [
          { trackId: "a", peakDb: -3, rmsDb: -6, channels: [channel(-3), channel(-4)] },
          { trackId: "b", peakDb: -12, rmsDb: -15, channels: [] },
        ],
        master,
      },
      0,
    );
    expect(store.trackLevels("a", 10)).toEqual([-3, -4]);
    expect(store.trackLevels("b", 10)).toEqual([-12, -12]);
    store.update({ tracks: [{ trackId: "b", peakDb: -6, rmsDb: -9, channels: [] }], master }, 20);
    expect(store.trackLevels("a", 30)).toEqual([-160, -160]);
    expect(store.trackLevels("b", 30)).toEqual([-6, -6]);
  });
});

describe("T-056 mixer view helpers", () => {
  it("labels returns A..Z, then AA, AB, ...", () => {
    expect([0, 1, 25, 26, 27, 51, 52].map(returnLabel)).toEqual(["A", "B", "Z", "AA", "AB", "AZ", "BA"]);
  });

  it("orders master snapshots like track snapshots", () => {
    const clock = new SnapshotClock();
    const first = { tracks: [], master: { id: "master" } };
    const second = { tracks: [], master: { id: "master" } };
    clock.received(first as never);
    const answeredAt = clock.now();
    clock.received(second as never);
    expect(clock.isNewer(first.master, answeredAt)).toBe(false);
    expect(clock.isNewer(second.master, answeredAt)).toBe(true);
  });

  it("stores the master meter under the id master", () => {
    const store = new MeterStore();
    const channel = (db: number) => ({ peakDb: db, rmsDb: db - 3 });
    store.update({ tracks: [], master: { peakDb: -2, rmsDb: -5, channels: [channel(-2), channel(-7)] } }, 0);
    expect(store.trackLevels("master", 10)).toEqual([-2, -7]);
  });

  it("remembers the bottom panel tab and falls back to the detail view", () => {
    expect(parseLayout(null).bottomView).toBe("detail");
    expect(parseLayout('{"bottomView":"mixer"}').bottomView).toBe("mixer");
    expect(parseLayout('{"bottomView":"session"}').bottomView).toBe("detail");
  });
});
