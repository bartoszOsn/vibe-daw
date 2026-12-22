// The take in progress (T-075), from transport.recordingProgress notifications (about 20 Hz while a
// recording runs, ADR-105/ADR-107). The arrangement draws one growing clip per recorded track from it.
// It is cleared as soon as the transport store reports no recording (the take was finished, e.g. by
// transport.stop): the finished clips then come with project.changed, which the engine sends at the same
// time, so the growing clip is replaced by the real one. Like the transport store it is a small external
// store, so 20 updates a second re-render only the growing clips, not the arrangement.
import type { NotificationParams, RecordingTake } from "@vibe-daw/schema";
import { useEffect, useState, useSyncExternalStore } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import type { TransportStore } from "../transport/transportStore";

export type RecordingProgress = NotificationParams<"transport.recordingProgress">;

type Listener = () => void;

export class RecordingStore {
  private progress: RecordingProgress | null = null;
  private readonly listeners = new Set<Listener>();

  readonly subscribe = (listener: Listener): (() => void) => {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  };

  readonly getSnapshot = (): RecordingProgress | null => this.progress;

  set(progress: RecordingProgress | null): void {
    if (progress === this.progress) return;
    this.progress = progress;
    for (const listener of [...this.listeners]) listener();
  }

  /** The take of `trackId` in the latest progress, if the track is being recorded. */
  take(trackId: string): RecordingTake | null {
    return this.progress?.takes.find((take) => take.trackId === trackId) ?? null;
  }
}

/**
 * Follows transport.recordingProgress while connected. Progress is dropped when the transport store
 * reports that no recording runs (a stale poll answer may drop it once; the next notification, 50 ms
 * later, brings it back).
 */
export function useRecordingStore(
  client: EngineClient,
  status: ConnectionStatus,
  transport: TransportStore,
): RecordingStore {
  const [store] = useState(() => new RecordingStore());
  useEffect(() => {
    if (status !== "open") return;
    const offProgress = client.onNotification("transport.recordingProgress", (params) => store.set(params));
    const offTransport = transport.subscribe(() => {
      if (transport.getSnapshot()?.recording.active !== true) store.set(null);
    });
    return () => {
      offProgress();
      offTransport();
      store.set(null);
    };
  }, [client, status, store, transport]);
  return store;
}

/** The take of `trackId` in progress, re-rendering the caller only when it changes. */
export function useRecordingTake(store: RecordingStore | null, trackId: string): RecordingTake | null {
  return useSyncExternalStore(store?.subscribe ?? noSubscribe, () => store?.take(trackId) ?? null);
}

const noSubscribe = (): (() => void) => () => undefined;
