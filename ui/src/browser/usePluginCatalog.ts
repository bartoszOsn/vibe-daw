// The plugin catalogue for the browser (T-052): plugins.list when the engine connects, and "Rescan plugins"
// = plugins.scan without paths (standard VST3 folders + folders scanned before), continued with the
// `remaining` files while a scan runs out of its time budget, then plugins.list again. The catalogue is
// engine state; the UI only shows it.
import type { PluginInfo } from "@vibe-daw/schema";
import { useCallback, useEffect, useRef, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";

/** One plugins.scan call takes at most about 40 s (ADR-060); allow for the answer. */
const SCAN_TIMEOUT_MS = 60_000;

export interface PluginCatalog {
  plugins: readonly PluginInfo[];
  scanning: boolean;
  /** Result of the last rescan for the status line, or null. */
  scanMessage: string | null;
  rescan(): void;
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

export function usePluginCatalog({
  client,
  status,
  onError,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  onError: (message: string) => void;
}): PluginCatalog {
  const [plugins, setPlugins] = useState<readonly PluginInfo[]>([]);
  const [scanning, setScanning] = useState(false);
  const [scanMessage, setScanMessage] = useState<string | null>(null);
  const scanningRef = useRef(false);
  const latest = useRef({ client, onError });
  useEffect(() => {
    latest.current = { client, onError };
  });

  const load = useCallback(async (): Promise<void> => {
    const { plugins: list } = await latest.current.client.call("plugins.list", {});
    setPlugins(list);
  }, []);

  useEffect(() => {
    if (status !== "open") return;
    load().catch((reason: unknown) => latest.current.onError(`Could not list plugins: ${errorText(reason)}`));
  }, [status, load]);

  const rescan = useCallback((): void => {
    if (scanningRef.current) return;
    scanningRef.current = true;
    setScanning(true);
    setScanMessage("Scanning plugins…");
    const run = async (): Promise<string> => {
      const engine = latest.current.client;
      let failed = 0;
      let result = await engine.call("plugins.scan", {}, { timeoutMs: SCAN_TIMEOUT_MS });
      failed += result.failed.length;
      // Continue while the scan makes progress (a file that never finishes would otherwise loop forever).
      while (!result.complete && result.remaining.length > 0) {
        const before = result.remaining.length;
        result = await engine.call(
          "plugins.scan",
          { paths: result.remaining },
          { timeoutMs: SCAN_TIMEOUT_MS },
        );
        failed += result.failed.length;
        if (result.remaining.length >= before) break;
      }
      await load();
      const incomplete = result.complete ? "" : ", not finished";
      return failed === 0
        ? `Scan done${incomplete}`
        : `Scan done: ${String(failed)} plugin(s) failed${incomplete}`;
    };
    run()
      .then((message) => setScanMessage(message))
      .catch((reason: unknown) => {
        setScanMessage(null);
        latest.current.onError(`Could not scan plugins: ${errorText(reason)}`);
      })
      .finally(() => {
        scanningRef.current = false;
        setScanning(false);
      });
  }, [load]);

  return { plugins, scanning, scanMessage, rescan };
}
