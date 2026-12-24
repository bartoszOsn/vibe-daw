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
import type { Device } from "@vibe-daw/schema";
import type { ReactNode } from "react";
import { ChoiceControl, ToggleControl } from "../controls/OptionControls";
import { ValueSlider } from "../controls/ValueControl";
import type { EngineClient } from "../engine/rpcClient";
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
  onError,
}: {
  client: EngineClient;
  device: Device;
  canEdit: boolean;
  editors: EditorAvailability;
  onError: (message: string) => void;
}) {
  const { parameters, clock } = useDeviceParameters(client, device.id, onError);
  const presets = useDevicePresets(client, device.id);
  const showEditor = device.kind === "vst3" && editors.available(device.id);
  return (
    <div className="device-body" data-testid={`device-panel-${device.id}`}>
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
      {parameters === null ? null : parameters.length === 0 ? (
        <p className="device-kind">{device.kind === "vst3" ? "VST3, no parameters" : "No parameters"}</p>
      ) : (
        // A group, not a list: the chain's list items are the devices.
        <div className="device-parameters" role="group" aria-label={`${device.name} parameters`}>
          {parameters.map((parameter) => (
            <ParameterRow
              key={parameter.id}
              client={client}
              device={device}
              parameter={parameter}
              clock={clock}
              canEdit={canEdit}
              onError={onError}
            />
          ))}
        </div>
      )}
    </div>
  );
}

/** One parameter: its name and the control that fits its type (T-126 `type`, T-161). */
function ParameterRow(props: ParameterControlOptions) {
  const { parameter } = props;
  const { shown, defaultValue, change, restoreDefault, common, numberProps } = useParameterControl(props);
  const { choices } = parameter;
  const control = (): ReactNode => {
    if (choices === undefined || choices.length < 2) return <ValueSlider {...numberProps} />;
    const last = choices.length - 1;
    const selected = Math.round(shown.normalized * last);
    const title = `${parameter.name}: ${choices[selected] ?? ""}${defaultValue === null ? "" : ". Delete for the default"}`;
    return parameter.type === "toggle" ? (
      <ToggleControl
        {...common}
        title={title}
        on={selected === last}
        text={choices[selected] ?? ""}
        onToggle={(on) => change(on ? 1 : 0)}
        onReset={restoreDefault}
      />
    ) : (
      <ChoiceControl
        {...common}
        title={title}
        options={choices}
        selected={selected}
        onSelect={(index) => change(index / last)}
        onReset={restoreDefault}
      />
    );
  };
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
      {control()}
    </div>
  );
}
