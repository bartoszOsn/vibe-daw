// Body of an expanded device in the device chain (T-054, Ableton's generic device panel): a preset menu
// (device.listPresets, hidden when the device has none), an "Edit" button that opens the plugin's own
// window (device.openEditor, VST3 only, hidden once the engine says it cannot show one) and one compact
// slider per parameter. The engine lists only the plugin's automatable parameters (ADR-066); a plugin
// with hundreds of them gets a scrolling list.
//
// The sliders reuse the track mixer's drag, keyboard and pending-value logic (ADR-064): a drag sends one
// device.setParameter on release, every key press one, a wheel gesture one after the wheel rests, a
// double-click (or Delete) one that resets to the device's default; each command is one undo step. The
// value shown is the engine's (position and display text) except while a gesture is previewed (position
// in percent: the engine formats a value only once it is set) and until a parameter list newer than the
// command's answer arrives (ParameterClock), so agent and plugin-window changes show up at once.
import type { Device, DeviceParameter } from "@vibe-daw/schema";
import { type CSSProperties, useEffect, useRef } from "react";
import { sliderKeyValue, useValueDrag } from "../arrangement/TrackMixer";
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
  snapNormalized,
} from "./parameterModel";

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** Shift drags ten times finer. */
const FINE_DRAG_FACTOR = 0.1;
/** A wheel gesture ends (and is sent) after the wheel rested this long. */
const WHEEL_IDLE_MS = 300;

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
  const setParameter = (parameterId: string, normalized: number): Promise<ParameterDisplay | null> => {
    if (!canEdit) return Promise.resolve(null);
    return client.call("device.setParameter", { deviceId: device.id, parameterId, normalized }).then(
      ({ parameter }) => ({ normalized: parameter.normalized, text: parameter.text }),
      (reason: unknown) => {
        onError(`Could not set ${device.name}: ${errorText(reason)}`);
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
            <div key={parameter.id} className="device-parameter">
              <ParameterSlider
                deviceName={device.name}
                parameter={parameter}
                clock={clock}
                enabled={canEdit}
                testId={`parameter-${device.id}-${parameter.id}`}
                send={(normalized) => setParameter(parameter.id, normalized)}
              />
            </div>
          ))}
        </div>
      )}
    </div>
  );
}

/** One parameter: its name and a horizontal slider showing the value text. */
function ParameterSlider({
  deviceName,
  parameter,
  clock,
  enabled,
  testId,
  send,
}: {
  deviceName: string;
  parameter: DeviceParameter;
  clock: ParameterClock;
  enabled: boolean;
  testId: string;
  send: (normalized: number) => Promise<ParameterDisplay | null>;
}) {
  const engineValue: ParameterDisplay = { normalized: parameter.normalized, text: parameter.text };
  const { value: shown, preview, commit } = usePendingValue(engineValue, parameter, clock);
  const sendValue = (normalized: number): void => {
    if (!enabled) return;
    commit({ normalized, text: previewText(normalized) }, send(normalized));
  };
  /** Keys, double-click and wheel compare with the shown value; nothing is sent for no change. */
  const sendChange = (normalized: number): void => {
    const snapped = snapNormalized(normalized, parameter);
    if (snapped !== shown.normalized) sendValue(snapped);
  };
  const showPreview = (normalized: number | null): void =>
    preview(normalized === null ? null : { normalized, text: previewText(normalized) });
  const drag = useValueDrag({
    value: shown.normalized,
    enabled,
    valueAt: (state, event) => {
      // Relative horizontal drag: the slider's width is the whole range.
      const width = event.currentTarget.getBoundingClientRect().width || 1;
      const factor = event.shiftKey ? FINE_DRAG_FACTOR : 1;
      return snapNormalized(state.startValue + ((event.clientX - state.startX) / width) * factor, parameter);
    },
    preview: showPreview,
    commit: sendValue,
  });

  // Wheel: changes the value while the slider has the focus (otherwise the wheel scrolls the list); one
  // command when the wheel rests. A native listener, because React's wheel listener is passive.
  const sliderRef = useRef<HTMLDivElement>(null);
  const wheel = useRef<{ start: number; value: number; timer: number } | null>(null);
  const latest = useRef({ shown: shown.normalized, parameter, enabled, sendValue, showPreview });
  useEffect(() => {
    latest.current = { shown: shown.normalized, parameter, enabled, sendValue, showPreview };
  });
  useEffect(() => {
    const element = sliderRef.current;
    if (element === null) return;
    const finish = (): void => {
      const gesture = wheel.current;
      if (gesture === null) return;
      window.clearTimeout(gesture.timer);
      wheel.current = null;
      // Like a drag: compared with the value the gesture started from (the shown value is the preview).
      if (gesture.value !== gesture.start) latest.current.sendValue(gesture.value);
      else latest.current.showPreview(null);
    };
    const onWheel = (event: WheelEvent): void => {
      const now = latest.current;
      if (!now.enabled || document.activeElement !== element || event.deltaY === 0) return;
      event.preventDefault();
      const start = wheel.current?.start ?? now.shown;
      const from = wheel.current?.value ?? now.shown;
      const step = parameterStep(now.parameter, event.shiftKey);
      const value = snapNormalized(from + (event.deltaY < 0 ? step : -step), now.parameter);
      if (wheel.current !== null) window.clearTimeout(wheel.current.timer);
      wheel.current = { start, value, timer: window.setTimeout(finish, WHEEL_IDLE_MS) };
      now.showPreview(value);
    };
    element.addEventListener("wheel", onWheel, { passive: false });
    element.addEventListener("blur", finish);
    return () => {
      element.removeEventListener("wheel", onWheel);
      element.removeEventListener("blur", finish);
      finish();
    };
  }, []);

  const reset = defaultOf(parameter);
  const unit = parameter.unit === "" ? "" : ` (${parameter.unit})`;
  return (
    <>
      <span className="device-parameter-name" title={`${parameter.name}${unit}`}>
        {parameter.name}
      </span>
      <div
        ref={sliderRef}
        className="device-parameter-slider"
        role="slider"
        tabIndex={enabled ? 0 : -1}
        aria-label={`${deviceName} ${parameter.name}`}
        aria-valuemin={0}
        aria-valuemax={1}
        aria-valuenow={shown.normalized}
        aria-valuetext={shown.text}
        aria-disabled={!enabled}
        aria-keyshortcuts={reset === null ? undefined : "Delete"}
        data-testid={testId}
        data-parameter-id={parameter.id}
        title={`${parameter.name}: ${shown.text}. Drag (Shift = fine), wheel when focused${reset === null ? "" : ", double-click for the default"}`}
        style={{ "--parameter-fill": `${String(shown.normalized * 100)}%` } as CSSProperties}
        {...drag}
        onDoubleClick={(event) => {
          event.stopPropagation();
          if (reset !== null) sendChange(reset);
        }}
        onKeyDown={(event) => {
          const next = sliderKeyValue(event, shown.normalized, {
            min: 0,
            max: 1,
            step: parameterStep(parameter, false),
            fine: parameterStep(parameter, true),
            page: parameterPageStep(parameter),
            reset: reset ?? shown.normalized,
          });
          if (next === null) return;
          event.preventDefault();
          event.stopPropagation();
          sendChange(next);
        }}
      >
        <span className="device-parameter-text">{shown.text}</span>
      </div>
    </>
  );
}
