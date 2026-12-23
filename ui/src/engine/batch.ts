// Typed helpers for edit.batch (T-028): several undoable commands as one undo step, all-or-nothing.
import type { BatchCommand, CommandName, CommandParams, CommandResult } from "@vibe-daw/schema";
import type { EngineClient } from "./rpcClient";

/** One entry of an edit.batch, type-checked against the command's params. */
export function batchEntry<N extends CommandName>(method: N, params: CommandParams<N>): BatchCommand {
  return { method, params };
}

/** The result of entry `index` of an edit.batch, typed as the result of `method` (which it ran). */
export function batchResult<N extends CommandName>(
  results: readonly object[],
  index: number,
  method: N,
): CommandResult<N> {
  const result = results[index];
  if (result === undefined)
    throw new Error(`edit.batch returned no result for ${method} at ${String(index)}`);
  // The engine returns entry i's result exactly as a single call of the same command would.
  return result as CommandResult<N>;
}

/** Runs `commands` as one undo step named `label`; resolves to the per-command results. */
export async function runBatch(
  client: EngineClient,
  label: string,
  commands: readonly BatchCommand[],
): Promise<readonly object[]> {
  const { results } = await client.call("edit.batch", { label, commands });
  return results;
}
