// Parameters and presets of one device in the device chain (T-054). Parameters live in the engine and are
// not part of the project snapshot, so the list is read with device.listParameters when the device's
// panel is shown and again after every project.changed notification: the engine sends one after each
// device.setParameter (from the UI, an agent or a plugin window gesture, ADR-075), device.loadPreset and
// undo/redo. At most one request per device is in flight; changes arriving meanwhile cause one more
// request when it returns. Only expanded (unfolded) devices of the shown chain mount this hook, so
// nothing is fetched for hidden devices and there is no polling.
import type { DeviceParameter, DevicePreset } from "@vibe-daw/schema";
import { useEffect, useLayoutEffect, useRef, useState } from "react";
import { type EngineClient, RpcError } from "../engine/rpcClient";
import { ParameterClock } from "./parameterModel";

export interface DeviceParameterList {
  /** The device's parameters in its own order, or null until the first answer. */
  parameters: readonly DeviceParameter[] | null;
  /** Orders the lists for the controls' pending values (see ParameterClock). */
  clock: ParameterClock;
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** A device removed while its list was requested (the chain re-renders without it). */
const isGone = (reason: unknown): boolean =>
  reason instanceof RpcError && reason.engineCode === "device_not_found";

export function useDeviceParameters(
  client: EngineClient,
  deviceId: string,
  onError: (message: string) => void,
): DeviceParameterList {
  const [clock] = useState(() => new ParameterClock());
  const [parameters, setParameters] = useState<readonly DeviceParameter[] | null>(null);
  const errorHandler = useRef(onError);
  useLayoutEffect(() => {
    errorHandler.current = onError;
  });

  useEffect(() => {
    let active = true;
    let inFlight = false;
    let again = false;
    const refresh = (): void => {
      if (inFlight) {
        again = true;
        return;
      }
      inFlight = true;
      again = false;
      const request = clock.issue();
      client
        .call("device.listParameters", { deviceId })
        .then(
          (result) => {
            if (!active) return;
            clock.answered(result.parameters, request);
            setParameters(result.parameters);
          },
          (reason: unknown) => {
            if (!active || isGone(reason)) return;
            errorHandler.current(`Could not read the device parameters: ${errorText(reason)}`);
          },
        )
        .finally(() => {
          inFlight = false;
          if (active && again) refresh();
        });
    };
    const offChanged = client.onNotification("project.changed", () => refresh());
    // A reconnect may have missed changes.
    const offStatus = client.onStatus((status) => {
      if (status === "open") refresh();
    });
    refresh();
    return () => {
      active = false;
      offChanged();
      offStatus();
    };
  }, [client, deviceId, clock]);

  return { parameters, clock };
}

/**
 * The presets a device can load (device.listPresets), read when its panel is shown; empty while loading
 * and for devices without presets (built-ins other than the synth, plugins with fewer than two programs, ADR-069).
 */
export function useDevicePresets(client: EngineClient, deviceId: string): readonly DevicePreset[] {
  const [presets, setPresets] = useState<{ deviceId: string; presets: readonly DevicePreset[] } | null>(null);
  useEffect(() => {
    let active = true;
    client.call("device.listPresets", { deviceId }).then(
      (result) => {
        if (active) setPresets({ deviceId, presets: result.presets });
      },
      () => {
        // No presets shown: listing presets is optional for the panel (a removed device, a lost connection).
      },
    );
    return () => {
      active = false;
    };
  }, [client, deviceId]);
  return presets?.deviceId === deviceId ? presets.presets : [];
}
