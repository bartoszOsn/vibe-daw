// Axes of the device graphs (T-163): plain values (Hz, dB, ms) to positions 0..1 and back, with their grid lines.
import type { DeviceParameter } from "@vibe-daw/schema";
import type { ValueScale } from "../controls/useValueDrag";

export interface GraphTick {
  value: number;
  /** Absent: a line without a number. */
  label?: string;
}

/** An axis: position 0 is its left or lower end. Values outside its range get positions outside 0..1. */
export interface GraphAxis extends ValueScale {
  min: number;
  max: number;
  ticks: readonly GraphTick[];
}

export function linearAxis(min: number, max: number, ticks: readonly GraphTick[] = []): GraphAxis {
  return {
    min,
    max,
    ticks,
    toPosition: (value) => (value - min) / (max - min),
    toValue: (position) => min + position * (max - min),
  };
}

export function logAxis(min: number, max: number, ticks: readonly GraphTick[] = []): GraphAxis {
  const range = Math.log(max / min);
  return {
    min,
    max,
    ticks,
    toPosition: (value) => Math.log(value / min) / range,
    toValue: (position) => min * Math.exp(position * range),
  };
}

const FREQUENCY_LABELS = new Map([
  [50, "50"],
  [100, "100"],
  [200, "200"],
  [500, "500"],
  [1000, "1k"],
  [2000, "2k"],
  [5000, "5k"],
  [10000, "10k"],
]);

/** 20 Hz to 20 kHz, the range of live spectra and of every frequency parameter. */
export const frequencyAxis: GraphAxis = logAxis(
  20,
  20000,
  [10, 100, 1000, 10000].flatMap((decade) =>
    [1, 2, 3, 4, 5, 6, 7, 8, 9]
      .map((digit) => digit * decade)
      .filter((value) => value > 20 && value < 20000)
      .map((value) => {
        const label = FREQUENCY_LABELS.get(value);
        return label === undefined ? { value } : { value, label };
      }),
  ),
);

/** The same for a narrow graph: only the decades have numbers (T-167). */
export const narrowFrequencyAxis: GraphAxis = {
  ...frequencyAxis,
  ticks: frequencyAxis.ticks.map(({ value, label }) =>
    label !== undefined && [100, 1000, 10000].includes(value) ? { value, label } : { value },
  ),
};

/** Levels or gains in dB with a labelled line every `every` dB; `signed`: +6 instead of 6. */
export function decibelAxis(min: number, max: number, every: number, signed = false): GraphAxis {
  const ticks: GraphTick[] = [];
  for (let value = Math.ceil(min / every) * every; value <= max; value += every) {
    const label = value < 0 ? `\u2212${String(-value)}` : `${signed && value > 0 ? "+" : ""}${String(value)}`;
    ticks.push({ value, label });
  }
  return linearAxis(min, max, ticks);
}

/** Rounds to a multiple of `step` (0.1 dB) without the noise of binary fractions. */
export function roundToStep(value: number, step: number): number {
  return Number((Math.round(value / step) * step).toFixed(6));
}

/** Rounds to four significant digits: 1037 Hz, 62.35 Hz. */
export function roundFrequency(value: number): number {
  return Number(value.toPrecision(4));
}

/** One key press for a frequency: a semitone, or a tenth of it. */
export const semitoneStep = (from: number, steps: number, fine: boolean): number =>
  roundFrequency(from * 2 ** (steps / (fine ? 120 : 12)));

/** One key press or wheel notch for a level or gain: 0.5 dB, or 0.1 dB. */
export const decibelStep = (from: number, steps: number, fine: boolean): number =>
  roundToStep(from + steps * (fine ? 0.1 : 0.5), 0.1);

/** One key press or wheel notch for a factor (Q, ratio) or a time: an eighth of a doubling, about 9 %, or a fifth of
    that, but at least `round`, so that small values do not stay where they are. */
export const factorStep =
  (round: number) =>
  (from: number, steps: number, fine: boolean): number => {
    const next = roundToStep(from * 2 ** (steps / (fine ? 40 : 8)), round);
    const least = roundToStep(from + Math.sign(steps) * round, round);
    return steps > 0 ? Math.max(next, least) : Math.min(next, least);
  };

/** One key press or wheel notch for a percentage: 1 %, the smallest step its number shows. */
export const percentStep = (from: number, steps: number): number => roundToStep(from + steps, 1);

/** The values a parameter can be dragged to on `axis`: rounded, and within the parameter's own range. */
export function parameterScale(
  axis: ValueScale,
  parameter: Pick<DeviceParameter, "minValue" | "maxValue">,
  round: (value: number) => number,
): ValueScale {
  return {
    toPosition: axis.toPosition,
    toValue: (position) => clampToRange(round(axis.toValue(position)), parameter),
  };
}

export function clampToRange(
  value: number,
  { minValue = -Infinity, maxValue = Infinity }: Pick<DeviceParameter, "minValue" | "maxValue">,
): number {
  return Math.min(maxValue, Math.max(minValue, value));
}

/**
 * SVG path of a function over an axis, `perPx` points per pixel. The path has a gap where the function gives null.
 * Positions far outside the graph are cut, because browsers draw huge coordinates badly.
 */
export function curvePath(
  x: GraphAxis,
  y: ValueScale,
  width: number,
  height: number,
  valueAt: (x: number) => number | null,
  perPx = 1,
): string {
  let path = "";
  let drawing = false;
  for (let point = 0; point <= Math.ceil(width * perPx); point += 1) {
    const at = Math.min(point / perPx, width);
    const value = valueAt(x.toValue(at / width));
    if (value === null || Number.isNaN(value)) {
      drawing = false;
      continue;
    }
    const position = Math.min(2, Math.max(-1, y.toPosition(value)));
    path += `${drawing ? "L" : "M"}${at.toFixed(perPx === 1 ? 1 : 2)} ${((1 - position) * height).toFixed(2)}`;
    drawing = true;
  }
  return path;
}
