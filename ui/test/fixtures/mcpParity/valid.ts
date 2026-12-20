// Every supported way to name a command, all statically known and in the real schema.
import type { BatchCommand } from "@vibe-daw/schema";
import { batchEntry, runBatch } from "../../../src/engine/batch";
import { EngineClient } from "../../../src/engine/rpcClient";

const client = new EngineClient("ws://127.0.0.1:1");

export async function valid(play: boolean): Promise<void> {
  await client.call("project.get", {});
  await client["call"]("transport.get", {});
  const method = play ? "transport.play" : "transport.stop";
  await client.call(method, {});
  const literal: BatchCommand = { method: "clip.split", params: { clipId: "c", beat: 1 } };
  await runBatch(client, "fixture", [batchEntry("clip.delete", { clipId: "c" }), literal]);
}

export function narrowed<N extends "track.rename" | "track.delete">(method: N): void {
  void client.call(method, {} as never);
}
