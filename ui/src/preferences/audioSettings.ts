// Pure helpers of the Preferences dialog (T-076, PreferencesDialog.tsx): the choices offered for the audio device
// (from audio.getDevices), the audio.setDevice params of one change and the latency text.
import type { AudioDevices, AudioDeviceSetup, AudioDeviceType, AudioSetDeviceParams } from "@vibe-daw/schema";

/** One field of the audio settings the user changed in the dialog. */
export type AudioSettingChange =
  | { field: "type"; value: string }
  | { field: "outputDevice"; value: string }
  | { field: "inputDevice"; value: string }
  /** The one device of a type without separate inputs (e.g. ASIO); `withInputs` keeps its inputs on or off. */
  | { field: "device"; value: string; withInputs: boolean }
  | { field: "sampleRate"; value: number }
  | { field: "bufferSize"; value: number };

/** audio.setDevice params for one change: only that field (ADR-099: the engine keeps or defaults the others). */
export function setDeviceParams(change: AudioSettingChange): AudioSetDeviceParams {
  switch (change.field) {
    case "type":
      return { type: change.value };
    case "outputDevice":
      return { outputDevice: change.value };
    case "inputDevice":
      return { inputDevice: change.value };
    case "device":
      return { outputDevice: change.value, inputDevice: change.withInputs ? change.value : "" };
    case "sampleRate":
      return { sampleRate: change.value };
    case "bufferSize":
      return { bufferSize: change.value };
  }
}

/** The device type that is open, if the engine reports it among its types. */
export function currentType(devices: AudioDevices): AudioDeviceType | undefined {
  const name = devices.current?.type;
  return name === undefined ? undefined : devices.types.find((type) => type.name === name);
}

/** True if the open type has one device for input and output (separateInputsAndOutputs false, e.g. ASIO or Vibe
    Test): the dialog then shows one device selector and an inputs switch instead of output and input selectors. */
export function isSingleDeviceType(devices: AudioDevices): boolean {
  const type = currentType(devices);
  return type !== undefined && !type.separateInputsAndOutputs;
}

/** For a single-device type: whether the open device has inputs that can be switched on. */
export function singleDeviceHasInputs(devices: AudioDevices): boolean {
  const type = currentType(devices);
  const output = devices.current?.outputDevice;
  return type !== undefined && output !== undefined && type.inputDevices.includes(output);
}

/** Input device choices of the open type: "" (no input) first, then the type's input devices. A type whose devices
    are both input and output (separateInputsAndOutputs false) offers only the open output device as input. */
export function inputChoices(devices: AudioDevices): string[] {
  const type = currentType(devices);
  if (type === undefined) return [""];
  const output = devices.current?.outputDevice ?? "";
  const names = type.separateInputsAndOutputs
    ? type.inputDevices
    : type.inputDevices.filter((name) => name === output);
  return ["", ...names];
}

/** `values` plus `current` if it is missing (so a select always shows the engine's value), sorted ascending. */
export function withCurrent(values: readonly number[], current: number | undefined): number[] {
  const all =
    current === undefined || current <= 0 || values.includes(current) ? [...values] : [...values, current];
  return all.sort((a, b) => a - b);
}

/** "48 kHz", "44.1 kHz", "88.2 kHz". */
export function formatSampleRate(rate: number): string {
  const khz = Math.round(rate / 100) / 10;
  return `${String(khz)} kHz`;
}

/** Milliseconds with one decimal, e.g. "5.3 ms"; "–" without a sample rate. */
export function formatMs(samples: number, sampleRate: number): string {
  if (!(sampleRate > 0)) return "–";
  return `${((samples / sampleRate) * 1000).toFixed(1)} ms`;
}

export interface LatencyText {
  /** The buffer as time, e.g. "256 samples = 5.3 ms". */
  buffer: string;
  /** Input latency as the device reports it (the drivers already include the buffer; AudioDeviceSetup schema). */
  input: string;
  /** Output latency as the device reports it (the buffer included, like the input latency). */
  output: string;
  /** Input plus output latency (what a monitored input is delayed by; what recording compensates). */
  overall: string;
}

/** Latency of the open device, as Ableton's Audio preferences show it (input, output and overall). The engine
    reports the driver's figures unchanged and the drivers include the buffer in them, so it is not added here. */
export function latencyText(setup: AudioDeviceSetup): LatencyText {
  const { bufferSize, sampleRate, inputLatencySamples: input, outputLatencySamples: output } = setup;
  return {
    buffer: `${String(bufferSize)} samples = ${formatMs(bufferSize, sampleRate)}`,
    input: formatMs(input, sampleRate),
    output: formatMs(output, sampleRate),
    overall: formatMs(input + output, sampleRate),
  };
}

/** True for Ctrl/Cmd+, (Ableton Live's Preferences/Settings). */
export function isPreferencesShortcut(
  event: Pick<KeyboardEvent, "ctrlKey" | "metaKey" | "shiftKey" | "altKey" | "key">,
): boolean {
  return (event.ctrlKey || event.metaKey) && !event.shiftKey && !event.altKey && event.key === ",";
}
