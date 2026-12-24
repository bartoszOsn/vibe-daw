// Binds one device parameter to a control (T-161): the value to show, the commands of every kind of change and the
// reason for a refused text. Used by the generic parameter list and meant for every other device panel: `numberProps`
// go to a ValueSlider or ValueKnob, `change` and `restoreDefault` serve dropdowns, switches and other controls.
//
// The value shown is the engine's (position and display text) except while a gesture is previewed and until a
// parameter list newer than the command's answer arrives (ParameterClock), so agent and plugin-window changes show
// up at once.
import type { Device, DeviceParameter, Gesture } from "@vibe-daw/schema";
import { useRef } from "react";
import { normalizeNumberText } from "../controls/numberText";
import type { ValueControlProps } from "../controls/ValueControl";
import { type EngineClient, isTargetGone } from "../engine/rpcClient";
import { usePendingValue } from "../mixer/useMixer";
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
  /** What the control shows now. */
  shown: ParameterDisplay;
  /** Position of the default, or null if the device reports none. */
  defaultValue: number | null;
  /** One change to a position, one undo step; nothing is sent when the control already shows it. */
  change: (normalized: number) => void;
  /** Restores the default as one undo step (does nothing if there is none, or if it is shown already). */
  restoreDefault: () => void;
  /** Props of every kind of control. */
  common: { label: string; enabled: boolean; testId: string };
  /** All props of a ValueSlider; a ValueKnob also needs its own (origin, showNumber). */
  numberProps: ValueControlProps;
}

export function useParameterControl({
  client,
  device,
  parameter,
  clock,
  canEdit,
  onError,
}: ParameterControlOptions): ParameterControl {
  const engineValue: ParameterDisplay = { normalized: parameter.normalized, text: parameter.text };
  const { value: shown, preview, commit } = usePendingValue(engineValue, parameter, clock);
  // The gesture in progress: the previewed position and the engine's text for the last value it answered. Only the
  // engine can format a value, so the text follows the live calls.
  const gestureValue = useRef<{ normalized: number; text: string | null } | null>(null);

  const call = (
    target: { normalized: number } | { value: number } | { text: string },
    gesture?: Gesture,
  ): Promise<ParameterDisplay> => {
    const params = { deviceId: device.id, parameterId: parameter.id, ...target };
    return client
      .call("device.setParameter", gesture === undefined ? params : { ...params, gesture })
      .then(({ parameter: set }) => ({ normalized: set.normalized, text: set.text }));
  };
  /** Sends a change; resolves to null if it failed, which is reported here. */
  const send = (
    target: { normalized: number } | { value: number },
    gesture?: Gesture,
  ): Promise<ParameterDisplay | null> =>
    call(target, gesture).catch((reason: unknown) => {
      // Live calls of a gesture (T-101) fail quietly: its "end" call reports the error. The end of a gesture whose
      // device was removed meanwhile is no error either: there is nothing left to set.
      if (gesture === undefined || (gesture.phase === "end" && !isTargetGone(reason))) {
        onError(`Could not set ${device.name}: ${reason instanceof Error ? reason.message : String(reason)}`);
      }
      return null;
    });

  const sendValue = (normalized: number, gesture?: Gesture): void => {
    const text = gestureValue.current?.text ?? previewText(normalized);
    gestureValue.current = null;
    if (!canEdit) return;
    commit({ normalized, text }, send({ normalized }, gesture));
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
    const answer = await send({ normalized }, gesture);
    if (answer !== null && gestureValue.current !== null) {
      gestureValue.current.text = answer.text;
      preview({ normalized: gestureValue.current.normalized, text: answer.text });
    }
    return answer;
  };

  const defaultValue = defaultOf(parameter);
  const restoreDefault = (): void => {
    if (!canEdit || defaultValue === null || defaultValue === shown.normalized) return;
    // By its plain value where that is exact: 1000 Hz, not 999.99994 Hz from the position.
    const target =
      device.kind === "vst3" || parameter.defaultValue === undefined
        ? { normalized: defaultValue }
        : { value: parameter.defaultValue };
    commit({ normalized: defaultValue, text: previewText(defaultValue) }, send(target));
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

  const snap = (normalized: number): number => snapNormalized(normalized, parameter);
  const common = {
    label: `${device.name} ${parameter.name}`,
    enabled: canEdit,
    testId: `parameter-${device.id}-${parameter.id}`,
  };
  return {
    shown,
    defaultValue,
    change: (normalized) => {
      if (normalized !== shown.normalized) sendValue(normalized);
    },
    restoreDefault,
    common,
    numberProps: {
      ...common,
      value: shown.normalized,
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
      preview: showPreview,
      commit: sendValue,
      live: canEdit ? sendLive : undefined,
      onText,
      onRefused: onError,
    },
  };
}
