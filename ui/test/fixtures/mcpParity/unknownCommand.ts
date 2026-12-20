// Commands that are not in schema/commands/ (does not type-check, on purpose).
import type { BatchCommand } from "@vibe-daw/schema";
import { batchEntry } from "../../../src/engine/batch";
import { EngineClient } from "../../../src/engine/rpcClient";

const client = new EngineClient("ws://127.0.0.1:1");

export function unknown(): BatchCommand[] {
  void client.call("clip.teleport", {});
  return [batchEntry("track.explode", {}), { method: "notes.sing" }];
}
