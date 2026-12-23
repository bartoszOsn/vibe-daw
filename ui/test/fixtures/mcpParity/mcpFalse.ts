// Commands that the fixture schema marks mcp: false (UI-only operations).
import { batchEntry, runBatch } from "../../../src/engine/batch";
import { EngineClient } from "../../../src/engine/rpcClient";

const client = new EngineClient("ws://127.0.0.1:1");

export async function uiOnly(): Promise<void> {
  await client.call("project.get", {});
  await client.call("debug.dumpState", {});
  await runBatch(client, "fixture", [
    batchEntry("clip.delete", { clipId: "c" }),
    batchEntry("debug.flush", {}),
  ]);
}
