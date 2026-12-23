// Version state shared by the Versions panel and the transport bar's A/B button (T-082): the open project's
// version.list (so both show version names) and one in-flight flag, so a panel command (save, switch, set A/B,
// diff) and an A/B toggle are never sent while the other is still running.
import type { CommandResult } from "@vibe-daw/schema";
import { useCallback, useEffect, useRef, useState } from "react";
import { type EngineClient, RpcError } from "../engine/rpcClient";

export type VersionList = CommandResult<"version.list">;

export interface VersionsState {
  /** version.list of the open project; null while unknown or without a saved project. */
  list: VersionList | null;
  /** True if the last version.list of this project failed. */
  failed: boolean;
  /** True while a version command (from the panel or the A/B button) runs. */
  busy: boolean;
  /**
   * Runs a version command unless another one runs; reports a failure as "Could not <what>: <reason>" and
   * re-reads the list afterwards. Resolves with the result, or null if it failed or was not sent.
   */
  run: <T>(what: string, command: () => Promise<T>) => Promise<T | null>;
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** project.changed causes after which the version list may differ. */
function changesVersionList(cause: string): boolean {
  return cause.startsWith("version.") || cause.startsWith("project.") || cause.startsWith("recovery.");
}

/**
 * The open project's versions, re-read when the project's folder changes and after commands that save, switch
 * or replace versions (from this app or any other client).
 */
export function useVersions(
  client: EngineClient,
  path: string | undefined,
  onError: (message: string) => void,
): VersionsState {
  // The list and the project folder it belongs to, so a list of another project is never shown.
  const [loaded, setLoaded] = useState<{ path: string; list: VersionList | null } | null>(null);
  const [request, setRequest] = useState(0);
  const reload = useCallback(() => setRequest((value) => value + 1), []);
  // The ref guards against a second command in the same event loop turn; the state re-renders the buttons.
  const runningRef = useRef(false);
  const [busy, setBusy] = useState(false);

  useEffect(
    () =>
      client.onNotification("project.changed", ({ cause }) => {
        if (changesVersionList(cause)) reload();
      }),
    [client, reload],
  );

  useEffect(() => {
    if (path === undefined) return;
    let current = true;
    client.call("version.list", {}).then(
      (result) => {
        if (current) setLoaded({ path, list: result });
      },
      (reason: unknown) => {
        if (!current) return;
        setLoaded({ path, list: null });
        // Saved projects only: a project that lost its path meanwhile is shown by the hint, not as an error.
        if (!(reason instanceof RpcError && reason.engineCode === "no_path"))
          onError(`Could not list the versions: ${errorText(reason)}`);
      },
    );
    return () => {
      current = false;
    };
  }, [client, path, request, onError]);

  const run = useCallback(
    async <T>(what: string, command: () => Promise<T>): Promise<T | null> => {
      if (runningRef.current) return null;
      runningRef.current = true;
      setBusy(true);
      try {
        return await command();
      } catch (reason: unknown) {
        onError(`Could not ${what}: ${errorText(reason)}`);
        return null;
      } finally {
        runningRef.current = false;
        setBusy(false);
        reload();
      }
    },
    [onError, reload],
  );

  const mine = path !== undefined && loaded?.path === path ? loaded : null;
  return { list: mine?.list ?? null, failed: mine !== null && mine.list === null, busy, run };
}
