// Binds one device parameter to a control (T-161): the value to show, the commands of every kind of change and the
// reason for a refused text. Used by the generic parameter list and meant for every other device panel: `numberProps`
// go to a ValueSlider or ValueKnob, `change` and `restoreDefault` serve dropdowns, switches and other controls.
//
// A graph works with plain values (Hz, dB, ms) instead: `plain` has the same preview, live and commit in them (T-163).
//
// The value shown is the engine's (position and display text) except while a gesture is previewed and until a
// parameter list newer than the command's answer arrives (ParameterClock), so agent and plugin-window changes show
// up at once.
import type { Device, DeviceParameter, Gesture } from "@vibe-daw/schema";
import { useRef } from "react";
import type { FrequencyChoice } from "../controls/FrequencyPicker";
import { normalizeNumberText } from "../controls/numberText";
import type { ValueControlProps } from "../controls/ValueControl";
import type { GestureSender } from "../engine/liveGesture";
import { type EngineClient, isTargetGone } from "../engine/rpcClient";
import { usePendingValue } from "../mixer/useMixer";
import {
  defaultOf,
  frequencyInHz,
  type ParameterClock,
  type ParameterDisplay,
  parameterPageStep,
  parameterStep,
  previewText,
  refusedText,
  snapNormalized,
} from "./parameterModel";

export interface ParameterControlOptions {
  client: EngineClient;
  device: Device;
  /** The parameter as useDeviceParameters returned it, with the clock of that list. */
  parameter: DeviceParameter;
  clock: ParameterClock;
  canEdit: boolean;
  onError: (message: string) => void;
}

export interface ParameterControl {
  parameter: DeviceParameter;
  /** What the control shows now. */
  shown: ParameterDisplay;
  /** Position of the default, or null if the device reports none. */
  defaultValue: number | null;
  /** One change to a position, one undo step; nothing is sent when the control already shows it. */
  change: (normalized: number) => void;
  /** What restoring the default sets, or null if there is none or it is shown already. */
  defaultTarget: ParameterTarget | null;
  /** Restores the default as one undo step (does nothing if there is none, or if it is shown already). */
  restoreDefault: () => void;
  /** Props of every kind of control. */
  common: { label: string; enabled: boolean; testId: string };
  /** All props of a ValueSlider; a ValueKnob also needs its own (origin, showNumber). */
  numberProps: ValueControlProps;
  /** The changes of `numberProps` in the parameter's plain unit; only for parameters with a plain `value`. */
  plain: {
    /** As ValueControlProps.outdated, for the plain value. */
    outdated: boolean;
    preview: (value: number | null) => void;
    commit: (value: number, gesture?: Gesture) => void;
    live: GestureSender<number, unknown> | undefined;
  };
}

/** A new value as a position or as a plain value. */
export type ParameterTarget = { normalized: number } | { value: number };

function displayOf({ normalized, value, text }: DeviceParameter): ParameterDisplay {
  return { normalized, value, text };
}

export function useParameterControl({
  client,
  device,
  parameter,
  clock,
  canEdit,
  onError,
}: ParameterControlOptions): ParameterControl {
  const engineValue = displayOf(parameter);
  const { value: shown, preview, commit } = usePendingValue(engineValue, parameter, clock);
  // The gesture in progress: the previewed value and the engine's last answer. Only the engine can format a value, or
  // turn a position into a plain value and back, so what the preview does not know follows the live calls.
  // `start` is the engine's value from before the gesture.
  const gestureValue = useRef<{
    target: ParameterTarget;
    answer: ParameterDisplay | null;
    start: ParameterDisplay;
  } | null>(null);
  const displayFor = (target: ParameterTarget, answer: ParameterDisplay | null): ParameterDisplay => {
    if ("value" in target) return { ...(answer ?? shown), ...target, outdated: "normalized" };
    return {
      value: answer?.value ?? shown.value,
      ...target,
      text: answer?.text ?? previewText(target.normalized),
      outdated: "value",
    };
  };

  const call = (target: ParameterTarget | { text: string }, gesture?: Gesture): Promise<ParameterDisplay> => {
    const params = { deviceId: device.id, parameterId: parameter.id, ...target };
    return client
      .call("device.setParameter", gesture === undefined ? params : { ...params, gesture })
      .then(({ parameter: set }) => displayOf(set));
  };
  /** Sends a change; resolves to null if it failed, which is reported here. */
  const send = (target: ParameterTarget, gesture?: Gesture): Promise<ParameterDisplay | null> =>
    call(target, gesture).catch((reason: unknown) => {
      // Live calls of a gesture (T-101) fail quietly: its "end" call reports the error. The end of a gesture whose
      // device was removed meanwhile is no error either: there is nothing left to set.
      if (gesture === undefined || (gesture.phase === "end" && !isTargetGone(reason))) {
        onError(`Could not set ${device.name}: ${reason instanceof Error ? reason.message : String(reason)}`);
      }
      return null;
    });

  /** A position back at the start of the gesture is sent as the plain value from there: the engine would turn the
      position into 4.330002 dB instead of 4.33, and the gesture would leave an undo step. */
  const exact = (target: ParameterTarget): ParameterTarget => {
    const start = gestureValue.current?.start;
    if (device.kind === "vst3" || start?.value === undefined || !("normalized" in target)) return target;
    return target.normalized === start.normalized ? { value: start.value } : target;
  };
  const sendValue = (target: ParameterTarget, gesture?: Gesture): void => {
    const display = displayFor(target, gestureValue.current?.answer ?? null);
    const sent = exact(target);
    gestureValue.current = null;
    if (!canEdit) return;
    commit(display, send(sent, gesture));
  };
  const showPreview = (target: ParameterTarget | null): void => {
    if (target === null) {
      gestureValue.current = null;
      preview(null);
      return;
    }
    const { answer, start } = gestureValue.current ?? { answer: null, start: engineValue };
    gestureValue.current = { target, answer, start };
    preview(displayFor(target, answer));
  };
  const sendLive = async (target: ParameterTarget, gesture: Gesture): Promise<unknown> => {
    const answer = await send(exact(target), gesture);
    if (answer !== null && gestureValue.current !== null) {
      gestureValue.current.answer = answer;
      preview(displayFor(gestureValue.current.target, answer));
    }
    return answer;
  };

  const defaultValue = defaultOf(parameter);
  // By its plain value where that is exact: 1000 Hz, not 999.99994 Hz from the position.
  // Shown already only if the position and the plain value agree: right after a change one of them is still the old one.
  const defaultShown =
    shown.normalized === defaultValue &&
    (parameter.defaultValue === undefined || shown.value === parameter.defaultValue);
  const defaultTarget =
    defaultValue === null || defaultShown
      ? null
      : device.kind === "vst3" || parameter.defaultValue === undefined
        ? { normalized: defaultValue }
        : { value: parameter.defaultValue };
  const restoreDefault = (): void => {
    if (!canEdit || defaultValue === null || defaultTarget === null) return;
    commit(
      { normalized: defaultValue, value: parameter.defaultValue, text: previewText(defaultValue) },
      send(defaultTarget),
    );
  };
  const onText = async (typed: string): Promise<string | null> => {
    try {
      const answer = await call({ text: normalizeNumberText(typed) });
      commit(answer, Promise.resolve(answer));
      return null;
    } catch (reason: unknown) {
      return refusedText(parameter, typed, reason);
    }
  };

  // The type, not the unit alone, tells a pitch from a rate: a chorus at 0.5 Hz is "continuous" (T-126).
  const frequency: FrequencyChoice | undefined =
    parameter.type !== "frequency"
      ? undefined
      : {
          ...frequencyInHz(shown, parameter),
          pick: async (hz) => {
            const text = `${String(hz)} Hz`;
            try {
              // A plugin may have no plain value (T-126); as a text the engine checks what the plugin made of it.
              const answer = await call(device.kind === "vst3" ? { text } : { value: hz });
              commit(answer, Promise.resolve(answer));
              return { value: answer.normalized };
            } catch (reason: unknown) {
              return { refusal: refusedText(parameter, text, reason, false) };
            }
          },
          restorePoint: () => {
            const start = shown;
            return () => {
              const { normalized, value } = start;
              commit(start, send(device.kind === "vst3" || value === undefined ? { normalized } : { value }));
            };
          },
        };

  const snap = (normalized: number): number => snapNormalized(normalized, parameter);
  const common = {
    label: `${device.name} ${parameter.name}`,
    enabled: canEdit,
    testId: `parameter-${device.id}-${parameter.id}`,
  };
  return {
    parameter,
    shown,
    defaultValue,
    defaultTarget,
    change: (normalized) => {
      if (normalized !== shown.normalized || shown.outdated === "normalized") sendValue({ normalized });
    },
    restoreDefault,
    common,
    numberProps: {
      ...common,
      value: shown.normalized,
      outdated: shown.outdated === "normalized",
      text: shown.text,
      title: `${parameter.name}: ${shown.text}. Drag (Shift = fine), click the number to type, wheel when focused${defaultValue === null ? "" : ", double-click for the default"}`,
      scale: { toPosition: (normalized) => normalized, toValue: snap },
      keys: {
        min: 0,
        max: 1,
        step: parameterStep(parameter, false),
        fine: parameterStep(parameter, true),
        page: parameterPageStep(parameter),
      },
      keyValue: snap,
      wheelStep: (from, direction, fine) => snap(from + direction * parameterStep(parameter, fine)),
      onReset: restoreDefault,
      preview: (normalized) => showPreview(normalized === null ? null : { normalized }),
      commit: (normalized, gesture) => sendValue({ normalized }, gesture),
      live: canEdit ? (normalized, gesture) => sendLive({ normalized }, gesture) : undefined,
      onText,
      onRefused: onError,
      frequency,
    },
    plain: {
      outdated: shown.outdated === "value",
      preview: (value) => showPreview(value === null ? null : { value }),
      commit: (value, gesture) => sendValue({ value }, gesture),
      live: canEdit ? (value, gesture) => sendLive({ value }, gesture) : undefined,
    },
  };
}
