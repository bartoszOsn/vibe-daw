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
//
// The value shown is the engine's (position and display text) except while a gesture is previewed and until a
// parameter list newer than the command's answer arrives (ParameterClock), so agent and plugin-window changes show
// up at once.
import type { Device, DeviceParameter, Gesture } from "@vibe-daw/schema";
import { type ReactNode, useRef } from "react";
import { normalizeNumberText } from "../controls/numberText";
import { ChoiceControl, ToggleControl } from "../controls/OptionControls";
import { ValueSlider } from "../controls/ValueControl";
import type { EngineClient } from "../engine/rpcClient";
import { usePendingValue } from "../mixer/useMixer";
import type { EditorAvailability } from "./useEditorAvailability";
import { useDeviceParameters, useDevicePresets } from "./useDeviceParameters";
import {
  defaultOf,
  type ParameterClock,
  type ParameterDisplay,
  parameterPageStep,
  parameterStep,
  previewText,
  refusedText,
  snapNormalized,
} from "./parameterModel";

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
  const setParameter = (
    parameterId: string,
    target: { normalized: number } | { value: number },
    gesture?: Gesture,
  ): Promise<ParameterDisplay | null> => {
    if (!canEdit) return Promise.resolve(null);
    const params = { deviceId: device.id, parameterId, ...target };
    return client.call("device.setParameter", gesture === undefined ? params : { ...params, gesture }).then(
      ({ parameter }) => ({ normalized: parameter.normalized, text: parameter.text }),
      (reason: unknown) => {
        // Live calls of a gesture (T-101) fail quietly: its "end" call reports the error.
        if (gesture === undefined || gesture.phase === "end") {
          onError(`Could not set ${device.name}: ${errorText(reason)}`);
        }
        return null;
      },
    );
  };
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
              deviceName={device.name}
              parameter={parameter}
              clock={clock}
              enabled={canEdit}
              testId={`parameter-${device.id}-${parameter.id}`}
              send={(normalized, gesture) => setParameter(parameter.id, { normalized }, gesture)}
              sendDefault={(normalized) =>
                // By its plain value where that is exact: 1000 Hz, not 999.99994 Hz from the position.
                setParameter(
                  parameter.id,
                  device.kind === "vst3" || parameter.defaultValue === undefined
                    ? { normalized }
                    : { value: parameter.defaultValue },
                )
              }
              sendText={(text) =>
                client
                  .call("device.setParameter", { deviceId: device.id, parameterId: parameter.id, text })
                  .then(({ parameter: set }) => ({ normalized: set.normalized, text: set.text }))
              }
              onError={onError}
            />
          ))}
        </div>
      )}
    </div>
  );
}

/** One parameter: its name and the control that fits its type (T-126 `type`, T-161). */
function ParameterRow({
  deviceName,
  parameter,
  clock,
  enabled,
  testId,
  send,
  sendDefault,
  sendText,
  onError,
}: {
  deviceName: string;
  parameter: DeviceParameter;
  clock: ParameterClock;
  enabled: boolean;
  testId: string;
  send: (normalized: number, gesture?: Gesture) => Promise<ParameterDisplay | null>;
  /** Restores the default, whose position is `normalized`. */
  sendDefault: (normalized: number) => Promise<ParameterDisplay | null>;
  /** Sets a typed text; rejects with the engine's error if it is refused. */
  sendText: (text: string) => Promise<ParameterDisplay>;
  onError: (message: string) => void;
}) {
  const engineValue: ParameterDisplay = { normalized: parameter.normalized, text: parameter.text };
  const { value: shown, preview, commit } = usePendingValue(engineValue, parameter, clock);
  // The gesture in progress: the previewed position and the engine's text for the last value it answered. Only the
  // engine can format a value, so the text follows the live calls.
  const gestureValue = useRef<{ normalized: number; text: string | null } | null>(null);

  const sendValue = (normalized: number, gesture?: Gesture): void => {
    const text = gestureValue.current?.text ?? previewText(normalized);
    gestureValue.current = null;
    if (!enabled) return;
    commit({ normalized, text }, send(normalized, gesture));
  };
  const showPreview = (normalized: number | null): void => {
    if (normalized === null) {
      gestureValue.current = null;
      preview(null);
      return;
    }
    const text = gestureValue.current?.text ?? null;
    gestureValue.current = { normalized, text };
    preview({ normalized, text: text ?? previewText(normalized) });
  };
  const sendLive = async (normalized: number, gesture: Gesture): Promise<unknown> => {
    const answer = await send(normalized, gesture);
    if (answer !== null && gestureValue.current !== null) {
      gestureValue.current.text = answer.text;
      preview({ normalized: gestureValue.current.normalized, text: answer.text });
    }
    return answer;
  };
  /** One change; nothing is sent when the control already shows it. */
  const change = (normalized: number): void => {
    if (normalized !== shown.normalized) sendValue(normalized);
  };

  const reset = defaultOf(parameter);
  const restoreDefault = (): void => {
    if (!enabled || reset === null || reset === shown.normalized) return;
    commit({ normalized: reset, text: previewText(reset) }, sendDefault(reset));
  };
  const common = { label: `${deviceName} ${parameter.name}`, enabled, testId };
  const { choices } = parameter;
  const control = (): ReactNode => {
    if (choices !== undefined && choices.length >= 2) {
      const last = choices.length - 1;
      const selected = Math.round(shown.normalized * last);
      const title = `${parameter.name}: ${choices[selected] ?? ""}${reset === null ? "" : ". Delete for the default"}`;
      if (parameter.type === "toggle") {
        return (
          <ToggleControl
            {...common}
            title={title}
            on={selected === last}
            text={choices[selected] ?? ""}
            onToggle={(on) => change(on ? 1 : 0)}
            onReset={() => restoreDefault()}
          />
        );
      }
      return (
        <ChoiceControl
          {...common}
          title={title}
          options={choices}
          selected={selected}
          onSelect={(index) => change(index / last)}
          onReset={() => restoreDefault()}
        />
      );
    }
    const snap = (normalized: number): number => snapNormalized(normalized, parameter);
    return (
      <ValueSlider
        {...common}
        value={shown.normalized}
        text={shown.text}
        title={`${parameter.name}: ${shown.text}. Drag (Shift = fine), click the number to type, wheel when focused${reset === null ? "" : ", double-click for the default"}`}
        scale={{ toPosition: (normalized) => normalized, toValue: snap }}
        keys={{
          min: 0,
          max: 1,
          step: parameterStep(parameter, false),
          fine: parameterStep(parameter, true),
          page: parameterPageStep(parameter),
        }}
        keyValue={snap}
        wheelStep={(from, direction, fine) => snap(from + direction * parameterStep(parameter, fine))}
        onReset={restoreDefault}
        preview={showPreview}
        commit={sendValue}
        live={enabled ? sendLive : undefined}
        onText={async (typed) => {
          try {
            const answer = await sendText(normalizeNumberText(typed));
            commit(answer, Promise.resolve(answer));
            return null;
          } catch (reason: unknown) {
            return refusedText(parameter, typed, reason);
          }
        }}
        onRefused={onError}
      />
    );
  };
  const unit = parameter.unit === "" ? "" : ` (${parameter.unit})`;
  return (
    <div className="device-parameter" data-parameter-type={parameter.type}>
      <span
        className="device-parameter-name"
        title={`${parameter.name}${unit}${reset === null ? "" : ". Double-click for the default"}`}
        onDoubleClick={() => restoreDefault()}
      >
        {parameter.name}
      </span>
      {control()}
    </div>
  );
}
