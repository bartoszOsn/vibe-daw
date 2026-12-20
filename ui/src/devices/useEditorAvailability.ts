// Which devices can open a plugin editor window (T-054). Only VST3 devices have one (built-ins answer
// device.openEditor with not_supported / no_editor, ADR-075), and only when the engine runs inside the
// desktop app: a headless engine (the UI in a plain browser) answers not_supported / headless. The UI
// cannot ask beforehand without opening a window, so the "Edit" button is shown for VST3 devices and
// hidden once the engine answered not_supported: for every device on "headless", for that device on
// "no_editor". Session view state, kept per engine connection.
import { useCallback, useMemo, useState } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { RpcError } from "../engine/rpcClient";

export interface EditorAvailability {
  /** False once the engine said it cannot show this device's editor. */
  available(deviceId: string): boolean;
  /** Opens (or brings to the front) the device's editor window; hides the button on not_supported. */
  open(deviceId: string): Promise<void>;
}

interface Unsupported {
  client: EngineClient;
  headless: boolean;
  devices: ReadonlySet<string>;
}

export function useEditorAvailability(client: EngineClient): EditorAvailability {
  const [state, setState] = useState<Unsupported>({ client, headless: false, devices: new Set() });
  // A new engine connection starts again (it may be the desktop app's engine).
  const current = state.client === client ? state : { client, headless: false, devices: new Set<string>() };
  const open = useCallback(
    async (deviceId: string): Promise<void> => {
      try {
        await client.call("device.openEditor", { deviceId });
      } catch (reason: unknown) {
        if (!(reason instanceof RpcError) || reason.engineCode !== "not_supported") throw reason;
        const why =
          typeof reason.data === "object" && reason.data !== null ? Reflect.get(reason.data, "reason") : null;
        setState((previous) => {
          const base =
            previous.client === client ? previous : { client, headless: false, devices: new Set<string>() };
          if (why === "no_editor") return { ...base, devices: new Set(base.devices).add(deviceId) };
          return { ...base, headless: true };
        });
      }
    },
    [client],
  );
  const { headless, devices } = current;
  return useMemo(
    () => ({ available: (deviceId: string) => !headless && !devices.has(deviceId), open }),
    [headless, devices, open],
  );
}
