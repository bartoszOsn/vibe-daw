// User-facing text for a refused transport.record (T-075; refusals from ADR-105).
import { RpcError } from "../engine/rpcClient";

/** Why transport.record refused (error.data.reason with engine code not_supported), if it did. */
export function recordRefusalReason(error: unknown): string | null {
  if (!(error instanceof RpcError) || error.engineCode !== "not_supported") return null;
  const data: unknown = error.data;
  if (typeof data !== "object" || data === null || !("reason" in data)) return null;
  const reason = (data as { reason: unknown }).reason;
  return typeof reason === "string" ? reason : null;
}

/** The message shown in the status bar when a recording could not start. */
export function recordFailureMessage(error: unknown): string {
  const reason = recordRefusalReason(error);
  if (reason === "nothing_armed")
    return "Nothing to record: arm a track (choose its input, then click its arm button) first.";
  if (reason === "loop") return "Loop recording is not supported: turn the loop off to record.";
  return `Could not start recording: ${error instanceof Error ? error.message : String(error)}`;
}
