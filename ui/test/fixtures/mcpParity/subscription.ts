// Subscriptions (T-127): mcp: false, but listed in scripts/mcpParity.ts.
import { EngineClient } from "../../../src/engine/rpcClient";

const client = new EngineClient("ws://127.0.0.1:1");

export async function watchMaster(): Promise<void> {
  await client.call("live.watch", { trackId: "master" });
  await client.call("live.unwatch", { trackId: "master" });
}
