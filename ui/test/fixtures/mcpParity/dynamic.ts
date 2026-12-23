// Command names that the check cannot know statically.
import type { BatchCommand, CommandName } from "@vibe-daw/schema";
import { batchEntry } from "../../../src/engine/batch";
import { EngineClient } from "../../../src/engine/rpcClient";

const client = new EngineClient("ws://127.0.0.1:1");

export function fromString(method: string): void {
  void client.call(method, {});
  const entry: BatchCommand = { method };
  void entry;
}

export function anyCommand<N extends CommandName>(method: N): void {
  void batchEntry(method, {} as never);
}

export const escaped = client.call.bind(client);
export const alsoEscaped = batchEntry;
