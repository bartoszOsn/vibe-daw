// "Recover unsaved work?" (T-086): once the UI is connected to an engine, recovery.list tells whether an engine
// stopped (crash, kill, quit) before work was saved; the newest entry is offered with Restore (recovery.restore, the
// project then arrives through project.changed), Discard (recovery.discard, then the next entry) or Later.
// An entry with partial recordings (T-108) says so: Restore keeps them as takes, Discard deletes their files; the ones
// Restore could not recover are reported through onError.
// Restore first runs the unsaved-changes check of New and Open (Save / Don't save / Cancel), because the engine's open
// project may hold an agent's unsaved work. Not shown on a read-only connection (it could not restore or discard).
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import type { RecoveryEntry } from "@vibe-daw/schema";
import { type ReactNode, useCallback, useEffect, useRef, useState } from "react";
import type { ReplaceDecision } from "../menu/useProjectCommands";
import { DialogFrame } from "./DialogFrame";
import { describeRecoveryEntry, describeUnrecoveredRecordings } from "./recoveryText";

export function useRecoveryPrompt({
  client,
  status,
  readOnly,
  confirmReplace,
  onError,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  readOnly: boolean;
  /** The unsaved-changes check of New/Open (useProjectCommands). */
  confirmReplace: () => Promise<ReplaceDecision>;
  onError: (message: string) => void;
}): ReactNode {
  const [entries, setEntries] = useState<readonly RecoveryEntry[]>([]);
  const [busy, setBusy] = useState(false);
  // While "Save changes?" is open this dialog steps aside (one modal at a time).
  const [confirming, setConfirming] = useState(false);
  // Asked once per engine client (a reconnect to the same engine does not ask again).
  const askedClient = useRef<EngineClient | null>(null);

  useEffect(() => {
    if (readOnly || status !== "open" || askedClient.current === client) return;
    askedClient.current = client;
    client.call("recovery.list", {}).then(
      (result) => setEntries(result.entries),
      (reason: unknown) =>
        onError(`recovery.list failed: ${reason instanceof Error ? reason.message : String(reason)}`),
    );
  }, [client, status, readOnly, onError]);

  const fail = useCallback(
    (method: string, reason: unknown): void => {
      setBusy(false);
      setEntries([]);
      onError(`${method} failed: ${reason instanceof Error ? reason.message : String(reason)}`);
    },
    [onError],
  );

  const discard = useCallback(
    (id: string): void => {
      setBusy(true);
      client.call("recovery.discard", { id }).then(
        () => {
          setBusy(false);
          setEntries((current) => current.filter((entry) => entry.id !== id)); // then the next one
        },
        (reason: unknown) => fail("recovery.discard", reason),
      );
    },
    [client, fail],
  );

  const restore = useCallback(
    (id: string): void => {
      setBusy(true);
      setConfirming(true);
      void (async () => {
        let decision: ReplaceDecision;
        try {
          decision = await confirmReplace();
        } finally {
          setConfirming(false);
        }
        if (!decision.proceed) {
          setBusy(false); // cancelled: offer the entry again
          return;
        }
        try {
          // discardCurrent only when the user said so: unsaved work that appears meanwhile is refused by the engine.
          const result = await client.call("recovery.restore", {
            id,
            discardCurrent: decision.discardCurrent,
          });
          setBusy(false);
          setEntries([]); // the remaining entries wait for the next start
          // T-108: partial recordings that could not become takes (their files stay; the user must know).
          const lost = describeUnrecoveredRecordings(result.unrecoveredRecordings ?? []);
          if (lost !== "") onError(lost);
        } catch (reason: unknown) {
          fail("recovery.restore", reason);
        }
      })();
    },
    [client, confirmReplace, fail, onError],
  );

  const entry = entries[0];
  if (readOnly || confirming || entry === undefined) return null;
  const more = entries.length - 1;
  return (
    <DialogFrame
      key={entry.id}
      role="alertdialog"
      title="Recover unsaved work?"
      description={describeRecoveryEntry(entry) + (more > 0 ? ` ${String(more)} more after this one.` : "")}
      onCancel={() => setEntries([])}
      onSubmit={() => restore(entry.id)}
    >
      <div className="dialog-buttons">
        <button type="button" disabled={busy} onClick={() => setEntries([])}>
          Later
        </button>
        <button type="button" disabled={busy} onClick={() => discard(entry.id)}>
          Discard
        </button>
        <button type="submit" className="dialog-primary" disabled={busy} autoFocus>
          Restore
        </button>
      </div>
    </DialogFrame>
  );
}
