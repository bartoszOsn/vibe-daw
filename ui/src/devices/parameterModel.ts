// Device parameter controls (T-054): pure helpers for the generic parameter sliders in the device chain.
// Every value the controls send is a normalized position (0..1, DeviceParameter.normalized), because only
// that is defined for every parameter (plain values are optional, ADR-066). The text shown next to a
// parameter is always the engine's display text, except while a drag or wheel gesture is previewed: the
// engine cannot format a value it has not been given, so the preview shows the position in percent.
import type { DeviceParameter } from "@vibe-daw/schema";
import { RpcError } from "../engine/rpcClient";
import type { SnapshotOrder } from "../mixer/snapshotClock";

/** Continuous parameters: arrow step, Shift fine step and Page step, in normalized units. */
export const PARAMETER_STEP = 0.01;
export const PARAMETER_FINE_STEP = 0.001;
export const PARAMETER_PAGE_STEP = 0.1;

/** What a parameter control shows: its position, its plain value (if the parameter has one) and the text next to it. */
export interface ParameterDisplay {
  normalized: number;
  value: number | undefined;
  text: string;
  /** Set until the engine has answered a change: only the engine turns a plain value into a position and back, so the
      other one of the two is still that from before the change (T-165). */
  outdated?: "normalized" | "value";
}

/** Number of discrete positions (>= 2), or null for a continuous parameter. */
export function discretePositions(parameter: Pick<DeviceParameter, "steps">): number | null {
  const steps = parameter.steps;
  return steps !== undefined && Number.isFinite(steps) && steps >= 2 ? Math.round(steps) : null;
}

/**
 * Clamps a position to 0..1 and, for a discrete parameter, snaps it to the nearest of its positions.
 * Continuous positions are kept exact: a reset must hit the device's default exactly (VibeTestGain's
 * 0 dB is 60/72; rounding it would show "-0.0 dB").
 */
export function snapNormalized(normalized: number, parameter: Pick<DeviceParameter, "steps">): number {
  const clamped = Math.min(1, Math.max(0, Number.isFinite(normalized) ? normalized : 0));
  const positions = discretePositions(parameter);
  if (positions === null) return clamped;
  return Math.round(clamped * (positions - 1)) / (positions - 1);
}

/** Arrow-key step (and wheel notch) of a parameter: one position for discrete ones. */
export function parameterStep(parameter: Pick<DeviceParameter, "steps">, fine: boolean): number {
  const positions = discretePositions(parameter);
  if (positions !== null) return 1 / (positions - 1);
  return fine ? PARAMETER_FINE_STEP : PARAMETER_STEP;
}

/** Page Up/Down step: a tenth of the range, at least one position. */
export function parameterPageStep(parameter: Pick<DeviceParameter, "steps">): number {
  const positions = discretePositions(parameter);
  return positions === null ? PARAMETER_PAGE_STEP : Math.max(1 / (positions - 1), PARAMETER_PAGE_STEP);
}

/** Text shown while a gesture is previewed (before the engine formats the value): the position in percent. */
export function previewText(normalized: number): string {
  return `${(normalized * 100).toFixed(1)} %`;
}

/** The engine's text for a narrow place (T-167): without the unit, with one decimal at most, from 1000 on with none. */
export function narrowNumber(text: string, unit: string): string {
  const number = unit !== "" && text.endsWith(` ${unit}`) ? text.slice(0, -unit.length - 1) : text;
  const value = Number(number);
  if (Number.isNaN(value)) return number;
  if (Math.abs(value) >= 1000) return String(Math.round(value));
  return /\.\d{2}/.test(number) ? String(Math.round(value * 10) / 10) : number;
}

/** A plain value for a message: at most two decimals. */
const plainNumber = (value: number): string => String(Math.round(value * 100) / 100);

/**
 * Why a typed text was refused, for the user. The engine's own message is written for agents (it names command
 * members), so a refused value is explained here; any other failure is passed on.
 */
export function refusedText(
  parameter: Pick<DeviceParameter, "name" | "text" | "unit" | "minValue" | "maxValue">,
  typed: string,
  reason: unknown,
  /** Whether to say what can be typed; not for a value that was chosen in another way. */
  withHint = true,
): string {
  if (!(reason instanceof RpcError) || reason.engineCode !== "invalid_params") {
    return `Could not set ${parameter.name}: ${reason instanceof Error ? reason.message : String(reason)}`;
  }
  const refused = `${parameter.name} cannot be set to \u201c${typed.trim()}\u201d.`;
  if (!withHint) return refused;
  const { minValue, maxValue } = parameter;
  const unit = parameter.unit === "" ? "" : ` ${parameter.unit}`;
  const hint =
    minValue !== undefined && maxValue !== undefined
      ? `Type a number from ${plainNumber(minValue)} to ${plainNumber(maxValue)}${unit}.`
      : `Type a value as the device shows it, for example ${parameter.text}.`;
  return `${refused} ${hint}`;
}

/** Hz per unit of the shown value: from its text (a plugin may mix "440 Hz" and "1.20 kHz"), else from the label. */
function hzPerUnit({ text }: Pick<ParameterDisplay, "text">, unit: string): number {
  const shown = /(k?hz)\s*$/i.exec(text)?.[1] ?? unit;
  return shown.trim().toLowerCase() === "khz" ? 1000 : 1;
}

/** The shown value and the range of a frequency parameter in Hz, as far as they are known (T-162). */
export function frequencyInHz(
  shown: Pick<ParameterDisplay, "text" | "value">,
  { unit, minValue, maxValue }: Pick<DeviceParameter, "unit" | "minValue" | "maxValue">,
): { hz: number | null; min: number | undefined; max: number | undefined } {
  const factor = hzPerUnit(shown, unit);
  const number = shown.value ?? /^\s*(\d+(?:\.\d+)?|\.\d+)\s*(?:k?hz)?\s*$/i.exec(shown.text)?.[1];
  return {
    hz: number === undefined ? null : Number(number) * factor,
    min: minValue === undefined ? undefined : minValue * factor,
    max: maxValue === undefined ? undefined : maxValue * factor,
  };
}

/** The value a double-click or Delete resets to: the device's default, or null if it reports none. */
export function defaultOf(parameter: Pick<DeviceParameter, "defaultNormalized" | "steps">): number | null {
  const fallback = parameter.defaultNormalized;
  return fallback === undefined ? null : snapNormalized(fallback, parameter);
}

/**
 * Orders the parameter lists of one device (the T-054 counterpart of SnapshotClock): the clock counts
 * the device.listParameters requests as they are issued and remembers with which request each
 * DeviceParameter object came. The engine answers device.setParameter before it broadcasts the
 * project.changed that makes the list refresh, so a list requested after the answer arrived holds the
 * sent change (or a newer one); usePendingValue shows the sent value until such a list is rendered.
 */
export class ParameterClock implements SnapshotOrder {
  private count = 0;
  private readonly requestOf = new WeakMap<object, number>();

  /** Records a new device.listParameters request and returns its number. */
  issue(): number {
    this.count += 1;
    return this.count;
  }

  /** Records that `parameters` are the answer to request `request`. */
  answered(parameters: readonly DeviceParameter[], request: number): void {
    for (const parameter of parameters) this.requestOf.set(parameter, request);
  }

  now(): number {
    return this.count;
  }

  isNewer(snapshot: object, time: number): boolean | null {
    const request = this.requestOf.get(snapshot);
    return request === undefined ? null : request > time;
  }
}
