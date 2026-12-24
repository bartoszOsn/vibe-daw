// T-163 AC3: subscriptions of the live graphs (LiveDataHub): one watch per target, however many draw it; it returns
// after a reconnect, and when the target comes back.
import type { CommandName } from "@vibe-daw/schema";
import { describe, expect, it, vi } from "vitest";
import { LiveDataHub, type LiveListener } from "../src/engine/liveData";
import type { ConnectionStatus, EngineClient } from "../src/engine/rpcClient";

const frequencies = [20, 200];

function fakeEngine() {
  const sent: string[] = [];
  const handlers = new Map<string, Set<(params: unknown) => void>>();
  const statusListeners = new Set<(status: ConnectionStatus) => void>();
  const state = { missing: false };
  const client = {
    connectionStatus: "open" as ConnectionStatus,
    call: (method: CommandName, params: { deviceId?: string }) => {
      sent.push(`${method} ${params.deviceId ?? ""}`);
      return state.missing && method === "live.watch"
        ? Promise.reject(new Error("no such device"))
        : Promise.resolve({ frequencies });
    },
    onNotification: (name: string, handler: (params: unknown) => void) => {
      const set = handlers.get(name) ?? new Set();
      handlers.set(name, set.add(handler));
      return () => set.delete(handler);
    },
    onStatus: (listener: (status: ConnectionStatus) => void) => {
      statusListeners.add(listener);
      return () => statusListeners.delete(listener);
    },
  };
  return {
    sent,
    state,
    hub: new LiveDataHub(client as unknown as EngineClient),
    notify: async (name: string, params: unknown = {}): Promise<void> => {
      for (const handler of [...(handlers.get(name) ?? [])]) handler(params);
      await Promise.resolve();
      await Promise.resolve();
    },
    setStatus: (status: ConnectionStatus): void => {
      client.connectionStatus = status;
      for (const listener of [...statusListeners]) listener(status);
    },
    handlerCount: (): number =>
      statusListeners.size + [...handlers.values()].reduce((sum, set) => sum + set.size, 0),
  };
}

const data = { deviceId: "7", output: { peakDb: -6, spectrum: [-10, -20] } };

describe("T-163 AC3 live data", () => {
  it("shares one watch between all who draw a target and ends it with the last of them", async () => {
    const engine = fakeEngine();
    const [a, b] = [vi.fn<LiveListener>(), vi.fn<LiveListener>()];
    const endA = engine.hub.subscribe({ deviceId: "7" }, a);
    const endB = engine.hub.subscribe({ deviceId: "7" }, b);
    expect(engine.sent).toEqual(["live.watch 7"]);
    await engine.notify("project.changed");
    await engine.notify("live.data", data);
    await engine.notify("live.data", { ...data, deviceId: "8" });
    expect(a.mock.calls).toEqual([[data, frequencies]]);
    expect(b.mock.calls).toEqual([[data, frequencies]]);
    endA();
    endA(); // a second call does nothing
    expect(engine.sent).toEqual(["live.watch 7"]);
    endB();
    expect(engine.sent).toEqual(["live.watch 7", "live.unwatch 7"]);
    expect(engine.handlerCount()).toBe(0);
  });

  it("watches again after a reconnect, and tells the listeners that the data stopped", () => {
    const engine = fakeEngine();
    const listener = vi.fn<LiveListener>();
    const end = engine.hub.subscribe({ deviceId: "7" }, listener);
    engine.setStatus("closed");
    expect(listener).toHaveBeenLastCalledWith(null, []);
    engine.setStatus("connecting");
    engine.setStatus("open");
    expect(engine.sent).toEqual(["live.watch 7", "live.watch 7"]);
    engine.setStatus("closed");
    end();
    expect(engine.sent).toHaveLength(2); // nothing to end without a connection
  });

  it("watches again when the engine ended the watch, or later when the device is back", async () => {
    const engine = fakeEngine();
    const listener = vi.fn<LiveListener>();
    engine.hub.subscribe({ deviceId: "7" }, listener);
    await engine.notify("live.ended", { deviceId: "7" });
    expect(engine.sent).toHaveLength(2);
    engine.state.missing = true;
    await engine.notify("live.ended", { deviceId: "7" });
    expect(engine.sent).toHaveLength(3);
    engine.state.missing = false;
    await engine.notify("project.changed"); // e.g. undo
    expect(engine.sent).toHaveLength(4);
    await engine.notify("project.changed");
    expect(engine.sent).toHaveLength(4);
  });
});
