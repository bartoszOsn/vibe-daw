// Body of an expanded device in the device chain (T-054, Ableton's generic device panel): a preset menu
// (device.listPresets, hidden when the device has none), an "Edit" button that opens the plugin's own
// window (device.openEditor, VST3 only, hidden once the engine says it cannot show one) and one compact
// control per parameter. The engine lists only the plugin's automatable parameters (ADR-066); a plugin
// with hundreds of them gets a scrolling list.
//
// T-161: the control fits the parameter's type: a dropdown for a choice, a switch for on/off, else a slider with
// its number inside. Dragging, typing, reset and keys are the shared rules of controls/ValueControl; a drag and a
// wheel gesture send their value live (device.setParameter calls with `gesture`), and each gesture, key press or
// typed value is one undo step. Double-clicking the name restores the default of every kind of control.
// The binding of a parameter to its control is useParameterControl, shared with the graphical panels.
//
// T-163: a built-in device with a graphical panel (panels/panelRegistry) shows that instead of the list.
import type { Device } from "@vibe-daw/schema";
import type { EngineClient } from "../engine/rpcClient";
import { GraphicalPanel } from "../panels/GraphicalPanel";
import { panelDefinitionOf } from "../panels/panelRegistry";
import type { TransportStore } from "../transport/transportStore";
import { ParameterInput } from "./ParameterInput";
import type { EditorAvailability } from "./useEditorAvailability";
import { useDeviceParameters, useDevicePresets } from "./useDeviceParameters";
import { type ParameterControlOptions, useParameterControl } from "./useParameterControl";

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

export function DevicePanel({
  client,
  device,
  canEdit,
  editors,
  transport,
  onError,
}: {
  client: EngineClient;
  device: Device;
  canEdit: boolean;
  editors: EditorAvailability;
  transport: TransportStore;
  onError: (message: string) => void;
}) {
  const { parameters, clock } = useDeviceParameters(client, device.id, onError);
  const presets = useDevicePresets(client, device.id);
  const definition = panelDefinitionOf(device);
  // A panel may work without parameters (T-163), e.g. for the sampler, whose settings are no parameters.
  const nothingToShow =
    parameters?.length === 0 && (definition === null || definition.parameterIds.length > 0);
  const showEditor = device.kind === "vst3" && editors.available(device.id);
  const shared = { client, device, clock, canEdit, onError };
  return (
    <div
      className="device-body"
      data-testid={`device-panel-${device.id}`}
      // Its room is reserved before the parameters are there, so the chain does not jump.
      style={definition === null ? undefined : { width: definition.width }}
    >
      {presets.length > 0 || showEditor ? (
        <div className="device-panel-bar">
          {presets.length > 0 ? (
            <select
              className="device-preset"
              aria-label={`${device.name} preset`}
              value=""
              disabled={!canEdit}
              onChange={(event) => {
                const presetId = event.currentTarget.value;
                if (presetId === "") return;
                client
                  .call("device.loadPreset", { deviceId: device.id, presetId })
                  .catch((reason: unknown) => onError(`Could not load the preset: ${errorText(reason)}`));
              }}
            >
              <option value="">Load preset…</option>
              {presets.map((preset) => (
                <option key={preset.id} value={preset.id}>
                  {preset.name}
                </option>
              ))}
            </select>
          ) : null}
          {showEditor ? (
            <button
              type="button"
              className="device-edit"
              aria-label={`Edit ${device.name}`}
              title="Open the plugin's window"
              onClick={() => {
                editors
                  .open(device.id)
                  .catch((reason: unknown) =>
                    onError(`Could not open the plugin window: ${errorText(reason)}`),
                  );
              }}
            >
              Edit
            </button>
          ) : null}
        </div>
      ) : null}
      {parameters === null ? null : nothingToShow ? (
        <p className="device-kind">{device.kind === "vst3" ? "VST3, no parameters" : "No parameters"}</p>
      ) : (
        // A group, not a list: the chain's list items are the devices.
        <div
          className={
            definition === null ? "device-parameters" : "device-parameters device-parameters-graphical"
          }
          role="group"
          aria-label={`${device.name} parameters`}
        >
          {definition === null ? (
            parameters.map((parameter) => (
              <ParameterRow key={parameter.id} {...shared} parameter={parameter} />
            ))
          ) : (
            <GraphicalPanel
              {...shared}
              definition={definition}
              parameters={parameters}
              transport={transport}
              row={(parameter) => <ParameterRow key={parameter.id} {...shared} parameter={parameter} />}
            />
          )}
        </div>
      )}
    </div>
  );
}

/** One parameter: its name and the control that fits its type (T-126 `type`, T-161). */
function ParameterRow(props: ParameterControlOptions) {
  const { parameter } = props;
  const control = useParameterControl(props);
  const { defaultValue, restoreDefault } = control;
  const unit = parameter.unit === "" ? "" : ` (${parameter.unit})`;
  return (
    <div className="device-parameter" data-parameter-type={parameter.type}>
      <span
        className="device-parameter-name"
        title={`${parameter.name}${unit}${defaultValue === null ? "" : ". Double-click for the default"}`}
        onDoubleClick={restoreDefault}
      >
        {parameter.name}
      </span>
      <ParameterInput control={control} />
    </div>
  );
}
