// Transport state (play state and playhead position) followed from the engine (T-032). The engine sends no
// transport notification (ADR-030), so the UI polls transport.get: every POLL_PLAYING_MS while playing
// (>= 20 Hz for the playhead), every POLL_IDLE_MS while stopped, and at once after every project.changed
// (play/stop/setPosition by any client broadcast it) and after the UI's own transport commands.
//
// The state lives in a small external store instead of React state at the App level, so a poll only
// re-renders the components that read it (playhead, position display, play button), not the arrangement.
import type { TransportState } from "@vibe-daw/schema";
import { useCallback, useEffect, useRef, useState, useSyncExternalStore } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";

/** Poll interval while playing: 30 Hz, comfortably above the 20 Hz the playhead needs. */
export const POLL_PLAYING_MS = 33;
/** Poll interval while stopped; catches changes no notification reports (e.g. the engine gave up playing). */
export const POLL_IDLE_MS = 500;

type Listener = () => void;

export class TransportStore {
  private state: TransportState | null = null;
  private readonly listeners = new Set<Listener>();

  readonly subscribe = (listener: Listener): (() => void) => {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  };

  readonly getSnapshot = (): TransportState | null => this.state;

  set(state: TransportState | null): void {
    if (state === this.state) return;
    this.state = state;
    for (const listener of [...this.listeners]) listener();
  }
}

/**
 * Creates the transport store and keeps it in sync with the engine of `client` while connected.
 * Returns the store (stable) and `refresh` (stable), which polls at once (after a UI command).
 */
export function useTransportStore(
  client: EngineClient,
  status: ConnectionStatus,
): { store: TransportStore; refresh: () => void } {
  const [store] = useState(() => new TransportStore());
  const refreshRef = useRef<() => void>(() => undefined);

  useEffect(() => {
    if (status !== "open") return;
    let active = true;
    let timer: ReturnType<typeof setTimeout> | undefined;
    let inFlight = false;
    // A poll requested while one is in flight runs right after it, so no change is missed.
    let again = false;

    const schedule = (delayMs: number): void => {
      if (timer !== undefined) clearTimeout(timer);
      timer = setTimeout(poll, delayMs);
    };
    function poll(): void {
      timer = undefined;
      if (!active) return;
      if (inFlight) {
        again = true;
        return;
      }
      inFlight = true;
      client.call("transport.get", {}).then(
        (state) => {
          inFlight = false;
          if (!active) return;
          store.set(state);
          schedule(again ? 0 : state.playing ? POLL_PLAYING_MS : POLL_IDLE_MS);
          again = false;
        },
        () => {
          // no_project or a lost connection: nothing to show; keep trying slowly while connected.
          inFlight = false;
          if (!active) return;
          store.set(null);
          // A refresh requested during the failed poll (e.g. project.new) runs at once.
          schedule(again ? 0 : POLL_IDLE_MS);
          again = false;
        },
      );
    }
    const pollNow = (): void => schedule(0);

    refreshRef.current = pollNow;
    const offChanged = client.onNotification("project.changed", pollNow);
    pollNow();
    return () => {
      active = false;
      if (timer !== undefined) clearTimeout(timer);
      offChanged();
      refreshRef.current = () => undefined;
      store.set(null);
    };
  }, [client, status, store]);

  const refresh = useCallback(() => refreshRef.current(), []);
  return { store, refresh };
}

/** The latest transport state, re-rendering the caller only when `select` returns a different value. */
export function useTransportValue<T>(store: TransportStore, select: (state: TransportState | null) => T): T {
  return useSyncExternalStore(store.subscribe, () => select(store.getSnapshot()));
}
