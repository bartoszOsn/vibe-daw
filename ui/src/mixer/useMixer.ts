// Track mixer commands for the header controls (T-055) and the mixer view (T-056): volume, pan, mute,
// solo and send levels; trackId "master" addresses the master channel. Each user gesture is one undo
// step: a click or key press sends one command, a drag sends its value live as it moves (T-101, calls with
// `gesture`, see engine/liveGesture.ts) and the engine records the drag as one step when it ends. The values shown always come from the engine
// (project.get / project.changed); the controls only keep a preview while dragging and the sent value
// until a snapshot newer than the command's answer is rendered (see usePendingValue).
import { createContext, useContext, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import type { Gesture } from "@vibe-daw/schema";
import { type EngineClient, isTargetGone } from "../engine/rpcClient";
import type { MeterStore } from "./meterStore";
import { SnapshotClock, type SnapshotOrder } from "./snapshotClock";

/**
 * Stable callbacks; the promises resolve to the engine's value after the change, or null on failure.
 * `gesture` marks a call of a live drag (T-101); failures of its "begin"/"update" calls are not reported
 * (the "end" call reports them).
 */
export interface MixerActions {
  setVolume(trackId: string, volumeDb: number, gesture?: Gesture): Promise<number | null>;
  setPan(trackId: string, pan: number, gesture?: Gesture): Promise<number | null>;
  setMute(trackId: string, muted: boolean): Promise<boolean | null>;
  setSolo(trackId: string, soloed: boolean): Promise<boolean | null>;
  /**
   * Sets the level of the send from `trackId` to `returnTrackId` (T-056): send.setLevel if the send
   * exists, else send.add at that level (one command either way, so one undo step). A live drag from "no
   * send" starts its gesture with send.add and continues with send.setLevel (T-101).
   */
  setSendLevel(
    trackId: string,
    returnTrackId: string,
    levelDb: number,
    exists: boolean,
    gesture?: Gesture,
  ): Promise<number | null>;
  /** Shows a message of a mixer control in the app's error banner (e.g. why a typed value was refused). */
  reportError(message: string): void;
}

export interface Mixer {
  actions: MixerActions;
  meters: MeterStore;
  /** Orders the received project snapshots (see usePendingValue). */
  snapshots: SnapshotClock;
  canEdit: boolean;
}

/** Provided by App around the arrangement; null (no controls work) outside it. */
export const MixerContext = createContext<Mixer | null>(null);

export function useMixerContext(): Mixer | null {
  return useContext(MixerContext);
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

export function useMixer({
  client,
  meters,
  canEdit,
  onError,
}: {
  client: EngineClient;
  meters: MeterStore;
  canEdit: boolean;
  onError: (message: string) => void;
}): Mixer {
  // Updated before the browser can deliver the next event, so a callback never sees a stale client.
  const latest = useRef({ client, canEdit, onError });
  useLayoutEffect(() => {
    latest.current = { client, canEdit, onError };
  });

  const [snapshots] = useState(() => new SnapshotClock());
  useEffect(
    () => client.onNotification("project.changed", ({ project }) => snapshots.received(project)),
    [client, snapshots],
  );

  const actions = useMemo<MixerActions>(() => {
    const run = <T, R>(
      label: string,
      call: () => Promise<T>,
      pick: (result: T) => R,
      gesture?: Gesture,
    ): Promise<R | null> => {
      if (!latest.current.canEdit) return Promise.resolve(null);
      return call().then(pick, (reason: unknown) => {
        // The end of a drag whose track was deleted meanwhile is no error either: there is nothing left to set.
        if (gesture === undefined || (gesture.phase === "end" && !isTargetGone(reason))) {
          latest.current.onError(`${label}: ${errorText(reason)}`);
        }
        return null;
      });
    };
    // The gesture is sent only when there is one (an ordinary change has no `gesture` member).
    const withGesture = <P extends object>(params: P, gesture: Gesture | undefined): P =>
      gesture === undefined ? params : { ...params, gesture };
    return {
      setVolume: (trackId, volumeDb, gesture) =>
        run(
          "Could not set the volume",
          () => latest.current.client.call("mixer.setVolume", withGesture({ trackId, volumeDb }, gesture)),
          (result) => (result.track ?? result.master)?.volumeDb ?? null, // `master` for trackId "master" (T-049)
          gesture,
        ),
      setPan: (trackId, pan, gesture) =>
        run(
          "Could not set the pan",
          () => latest.current.client.call("mixer.setPan", withGesture({ trackId, pan }, gesture)),
          (result) => (result.track ?? result.master)?.pan ?? null, // `master` for trackId "master" (T-049)
          gesture,
        ),
      setMute: (trackId, muted) =>
        run(
          "Could not mute the track",
          () => latest.current.client.call("track.setMute", { trackId, muted }),
          ({ track }) => track?.muted ?? null,
        ),
      setSolo: (trackId, soloed) =>
        run(
          "Could not solo the track",
          () => latest.current.client.call("track.setSolo", { trackId, soloed }),
          ({ track }) => track?.soloed ?? null,
        ),
      setSendLevel: (trackId, returnTrackId, levelDb, exists, gesture) =>
        run(
          "Could not set the send level",
          () =>
            exists
              ? latest.current.client.call(
                  "send.setLevel",
                  withGesture({ trackId, returnTrackId, levelDb }, gesture),
                )
              : latest.current.client.call(
                  "send.add",
                  withGesture({ trackId, returnTrackId, levelDb }, gesture),
                ),
          ({ track }) => track.sends.find((send) => send.returnTrackId === returnTrackId)?.levelDb ?? null,
          gesture,
        ),
      reportError: (message) => latest.current.onError(message),
    };
  }, []);

  return useMemo(() => ({ actions, meters, snapshots, canEdit }), [actions, meters, snapshots, canEdit]);
}

interface Pending<T> {
  value: T;
  id: number;
  /** Clock time when the engine answered, null while the command is in flight. */
  answeredAt: number | null;
  /** The snapshot rendered when the engine answered (fallback for snapshots the clock does not know). */
  answeredSnapshot: object | null;
}

/**
 * The value a control shows: the drag preview while dragging, then the value it sent (the engine's
 * answer once it arrived) until a snapshot received after that answer is rendered; otherwise always the
 * engine's value, so an agent's change shows up at once and is never reverted by the UI. Snapshots are
 * ordered by the mixer's SnapshotClock rather than compared by value or by "the next render": React may
 * render two quick snapshots at once, and several quick commands may be answered before the snapshot of
 * the first one is rendered. `snapshot` is the Track object (a new one per snapshot).
 */
export function usePendingValue<T>(
  engineValue: T,
  snapshot: object,
  clock: SnapshotOrder | null,
): {
  value: T;
  /** True while a committed value is shown instead of the engine's (sent, no newer snapshot yet). */
  pending: boolean;
  /** Shows `value` while dragging (null ends the preview). */
  preview(value: T | null): void;
  /** Shows `value` until `sent` settled and a snapshot newer than its answer is rendered. */
  commit(value: T, sent: Promise<T | null>): void;
} {
  const [dragValue, setDragValue] = useState<{ value: T } | null>(null);
  const [pending, setPending] = useState<Pending<T> | null>(null);
  const latest = useRef({ snapshot, clock });
  const nextId = useRef(0);
  useLayoutEffect(() => {
    latest.current = { snapshot, clock };
  }, [snapshot, clock]);

  // Adjusting state while rendering, as React recommends.
  if (pending !== null && pending.answeredAt !== null) {
    const newer = clock?.isNewer(snapshot, pending.answeredAt) ?? null;
    if (newer === true || (newer === null && snapshot !== pending.answeredSnapshot)) setPending(null);
  }

  const controls = useMemo(
    () => ({
      preview: (value: T | null) => setDragValue(value === null ? null : { value }),
      commit: (value: T, sent: Promise<T | null>) => {
        nextId.current += 1;
        const id = nextId.current;
        setDragValue(null);
        setPending({ value, id, answeredAt: null, answeredSnapshot: null });
        void sent.then((result) => {
          // Read now, not in the updater: by the time React runs it, more snapshots may have arrived.
          const { snapshot: shown, clock: shownClock } = latest.current;
          const answeredAt = shownClock?.now() ?? 0;
          setPending((current) => {
            if (current?.id !== id) return current; // a newer command replaced it
            if (result === null) return null; // failed: show the engine value
            return { value: result, id, answeredAt, answeredSnapshot: shown };
          });
        });
      },
    }),
    [],
  );

  let value = engineValue;
  if (dragValue !== null) value = dragValue.value;
  else if (pending !== null) value = pending.value;
  return { value, pending: pending !== null, ...controls };
}
