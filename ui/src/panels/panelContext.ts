// What a graphical device panel works with (T-163). The frame (GraphicalPanel) provides it, so a panel is a component
// without props and never deals with the connection, permissions or errors itself.
import type { Device, DeviceParameter } from "@vibe-daw/schema";
import { createContext, useContext } from "react";
import type { ParameterClock } from "../devices/parameterModel";
import { type ParameterControl, useParameterControl } from "../devices/useParameterControl";
import type { EngineClient } from "../engine/rpcClient";
import { type TransportStore, useTransportValue } from "../transport/transportStore";

export interface PanelEnvironment {
  client: EngineClient;
  device: Device;
  /** The track (or group, return, "master") the device is on. */
  trackId: string;
  parameters: ReadonlyMap<string, DeviceParameter>;
  clock: ParameterClock;
  transport: TransportStore;
  canEdit: boolean;
  onError: (message: string) => void;
}

export const PanelContext = createContext<PanelEnvironment | null>(null);

export function usePanel(): PanelEnvironment {
  const panel = useContext(PanelContext);
  if (panel === null) throw new Error("usePanel outside a GraphicalPanel");
  return panel;
}

/**
 * One parameter of the panel's device. Call it once per parameter and give the same result to the graph and to the
 * number, so that both show a change at once, whichever of them is dragged. `id` must be in the panel's `parameterIds`.
 */
export function usePanelParameter(id: string): ParameterControl {
  const panel = usePanel();
  const parameter = panel.parameters.get(id);
  if (parameter === undefined) throw new Error(`${panel.device.name} has no parameter ${id}`);
  return useParameterControl({ ...panel, parameter });
}

/** Assumed until the engine has told its rate, and while no audio device is open (the default of every render). */
const DEFAULT_SAMPLE_RATE = 48000;

/** The rate the engine plays at: the response of a filter depends on it. */
export function useSampleRate(): number {
  const rate = useTransportValue(usePanel().transport, (state) => state?.audioOutput.sampleRate ?? 0);
  return rate > 0 ? rate : DEFAULT_SAMPLE_RATE;
}
