// The graphical panels by device (T-163). A new panel is one module that exports a PanelDefinition, plus its line in
// `definitions`. Devices without an entry, and every plugin, keep the generic parameter list.
import type { Device } from "@vibe-daw/schema";
import type { ComponentType } from "react";
import { chorusPanel } from "./chorus/ChorusPanel";
import { compressorPanel } from "./compressor/CompressorPanel";
import { delayPanel } from "./delay/DelayPanel";
import { eqPanel } from "./eq/EqPanel";
import { filterPanel } from "./filter/FilterPanel";
import { reverbPanel } from "./reverb/ReverbPanel";
import { synthPanel } from "./synth/SynthPanel";

export interface PanelDefinition {
  /** `Device.pluginId` of the built-in device. */
  pluginId: string;
  /** The parameters `Panel` shows. The frame lists all others below it, so none is ever out of reach. */
  parameterIds: readonly string[];
  /** Width of the panel in CSS px. Its height follows the detail view. */
  width: number;
  /** Rendered inside a PanelContext, only when the device has all of `parameterIds`. */
  Panel: ComponentType;
}

const definitions: readonly PanelDefinition[] = [
  eqPanel,
  filterPanel,
  compressorPanel,
  delayPanel,
  reverbPanel,
  chorusPanel,
  synthPanel,
];

export function panelDefinitionOf(device: Pick<Device, "kind" | "pluginId">): PanelDefinition | null {
  if (device.kind !== "builtin") return null;
  return definitions.find(({ pluginId }) => pluginId === device.pluginId) ?? null;
}
