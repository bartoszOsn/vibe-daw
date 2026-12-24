// Live spectra and gain reduction for the graphs (T-163, engine: live.watch, ADR T-127-1). Everyone who draws a target
// shares one watch per connection; it ends with the last of them. While the target is watched it follows the
// connection: a reconnect, or a project that has the same device again (A/B comparison), starts it again.
// Listeners are plain callbacks, so a message never renders a React component by itself.
import type { LiveDataParams } from "@vibe-daw/schema";
import type { EngineClient } from "./rpcClient";

export type LiveTarget = { deviceId: string } | { trackId: string };

/** Gets every message of the target with the frequencies of its spectra, and null when the data stops for good (the
    connection is lost, the target is gone). A silent target sends one silent message, not null. */
export type LiveListener = (data: LiveDataParams | null, frequencies: readonly number[]) => void;

interface Watch {
  target: LiveTarget;
  listeners: Set<LiveListener>;
  /** False while the engine has no such target; every project change then tries again. */
  known: boolean;
}

const keyOf = (target: { deviceId?: string; trackId?: string }): string =>
  target.deviceId === undefined ? `track:${target.trackId ?? ""}` : `device:${target.deviceId}`;

export class LiveDataHub {
  private readonly watches = new Map<string, Watch>();
  private frequencies: readonly number[] = [];
  private detach: (() => void) | null = null;

  constructor(private readonly client: EngineClient) {}

  /** Starts sending the target's data to `listener`; returns the function that ends it. */
  subscribe(target: LiveTarget, listener: LiveListener): () => void {
    const key = keyOf(target);
    let watch = this.watches.get(key);
    if (watch === undefined) {
      this.attach();
      watch = { target, listeners: new Set(), known: true };
      this.watches.set(key, watch);
      this.start(watch);
    }
    const { listeners } = watch;
    listeners.add(listener);
    return () => {
      if (!listeners.delete(listener) || listeners.size > 0) return;
      this.watches.delete(key);
      if (this.client.connectionStatus === "open") {
        this.client.call("live.unwatch", target).catch(() => undefined); // nothing to end: also fine
      }
      if (this.watches.size === 0) {
        this.detach?.();
        this.detach = null;
      }
    };
  }

  private start(watch: Watch): void {
    if (this.client.connectionStatus !== "open") return; // starts when the connection opens
    watch.known = true;
    this.client.call("live.watch", watch.target).then(
      ({ frequencies }) => {
        this.frequencies = frequencies;
      },
      () => {
        watch.known = false;
      },
    );
  }

  private attach(): void {
    const { client } = this;
    const off = [
      client.onNotification("live.data", (data) => {
        for (const listener of [...(this.watches.get(keyOf(data))?.listeners ?? [])]) {
          listener(data, this.frequencies);
        }
      }),
      client.onNotification("live.ended", (target) => {
        const watch = this.watches.get(keyOf(target));
        if (watch === undefined) return;
        this.stopped(watch);
        this.start(watch); // another state of the project may have the same device or track
      }),
      client.onNotification("project.changed", () => {
        for (const watch of this.watches.values()) if (!watch.known) this.start(watch);
      }),
      client.onStatus((status) => {
        for (const watch of [...this.watches.values()]) {
          if (status === "open") this.start(watch);
          else this.stopped(watch);
        }
      }),
    ];
    this.detach = () => {
      for (const unsubscribe of off) unsubscribe();
    };
  }

  private stopped(watch: Watch): void {
    for (const listener of [...watch.listeners]) listener(null, this.frequencies);
  }
}

const hubs = new WeakMap<EngineClient, LiveDataHub>();

/** The hub of a connection. */
export function liveDataOf(client: EngineClient): LiveDataHub {
  let hub = hubs.get(client);
  if (hub === undefined) {
    hub = new LiveDataHub(client);
    hubs.set(client, hub);
  }
  return hub;
}
