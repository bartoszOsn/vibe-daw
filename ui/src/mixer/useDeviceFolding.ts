// Collapsed (folded) devices in the device chain view (T-053). View state, like selection and zoom: it
// is not part of the project, never reaches the engine and changes nothing in the sound, so it needs no
// command. Kept for the session by device id (so it survives switching tracks or closing the chain) and
// cleared when another project is created or opened (device ids may repeat across projects).
import { useCallback, useEffect, useState } from "react";
import type { EngineClient } from "../engine/rpcClient";

export interface DeviceFolding {
  collapsed: ReadonlySet<string>;
  toggle(deviceId: string): void;
}

export function useDeviceFolding(client: EngineClient): DeviceFolding {
  const [collapsed, setCollapsed] = useState<ReadonlySet<string>>(() => new Set());
  useEffect(
    () =>
      client.onNotification("project.changed", ({ cause }) => {
        if (cause === "project.new" || cause === "project.open") setCollapsed(new Set());
      }),
    [client],
  );
  const toggle = useCallback((deviceId: string): void => {
    setCollapsed((current) => {
      const next = new Set(current);
      if (!next.delete(deviceId)) next.add(deviceId);
      return next;
    });
  }, []);
  return { collapsed, toggle };
}
