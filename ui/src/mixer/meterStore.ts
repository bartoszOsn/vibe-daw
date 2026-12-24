// Track level meters (T-055), fed by the engine's mixer.meters notification (ADR-059: about 20 per second
// while playing, nothing after stop, -160 dBFS = -inf). The store only keeps the latest message and when
// it arrived; each meter animates itself (requestAnimationFrame, see useMeterLevels) and lets its level
// fall on its own when messages stop, so a stopped transport never leaves a frozen meter. Meter updates
// never re-render React components.
import type { MixerMeters } from "@vibe-daw/schema";
import { useEffect, useState } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { METER_SILENCE_DB } from "./mixerScale";

/** A message older than this counts as silence (the engine sends every ~50 ms while playing). */
export const METER_STALE_MS = 250;
/** How fast a displayed level falls when the incoming level is lower or messages stopped. */
export const METER_DECAY_DB_PER_S = 24;

/** Stereo levels [left, right] in dBFS. */
export type StereoLevels = readonly [number, number];

export const SILENT_LEVELS: StereoLevels = [METER_SILENCE_DB, METER_SILENCE_DB];

/** Id of the master channel in mixer commands (ADR-065) and in this store. */
export const MASTER_ID = "master";

type Listener = () => void;

export class MeterStore {
  /** Levels of the latest message by track id (a lookup per meter and frame stays O(1)). */
  private latest = new Map<string, StereoLevels>();
  private receivedAt = 0;
  private readonly listeners = new Set<Listener>();

  /** Stores a mixer.meters message received at `now` (ms, performance.now()). */
  update(meters: MixerMeters, now: number): void {
    const levels = new Map<string, StereoLevels>();
    for (const meter of meters.tracks) {
      const left = meter.channels[0]?.peakDb ?? meter.peakDb;
      const right = meter.channels[1]?.peakDb ?? left;
      levels.set(meter.trackId, [left, right]);
    }
    // The master meter (T-056) is stored under MASTER_ID; track ids are numeric, so it never collides.
    const masterLeft = meters.master.channels[0]?.peakDb ?? meters.master.peakDb;
    levels.set(MASTER_ID, [masterLeft, meters.master.channels[1]?.peakDb ?? masterLeft]);
    this.latest = levels;
    this.receivedAt = now;
    for (const listener of [...this.listeners]) listener();
  }

  subscribe(listener: Listener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  /** Peak levels of a track (or MASTER_ID) at `now`: silence for an unknown track or when the last message is stale. */
  trackLevels(trackId: string, now: number): StereoLevels {
    if (now - this.receivedAt > METER_STALE_MS) return SILENT_LEVELS;
    return this.latest.get(trackId) ?? SILENT_LEVELS;
  }
}

/**
 * The level to display after `elapsedMs`: the target at once if it is higher, otherwise falling from the
 * shown level at `decayDbPerS`, never below the target.
 */
export function decayedLevel(
  shownDb: number,
  targetDb: number,
  elapsedMs: number,
  decayDbPerS = METER_DECAY_DB_PER_S,
): number {
  if (targetDb >= shownDb) return targetDb;
  return Math.max(targetDb, shownDb - (decayDbPerS * Math.max(0, elapsedMs)) / 1000);
}

/** Creates the meter store for `client` and feeds it every mixer.meters notification. */
export function useMeterStore(client: EngineClient): MeterStore {
  const [store] = useState(() => new MeterStore());
  useEffect(
    () => client.onNotification("mixer.meters", (meters) => store.update(meters, performance.now())),
    [client, store],
  );
  return store;
}
