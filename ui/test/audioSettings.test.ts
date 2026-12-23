// T-076: pure helpers of the Preferences dialog - audio.setDevice params of one change, device choices and the
// latency text.
import type { AudioDevices, AudioDeviceSetup } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import {
  formatSampleRate,
  inputChoices,
  isPreferencesShortcut,
  isSingleDeviceType,
  latencyText,
  setDeviceParams,
  singleDeviceHasInputs,
  withCurrent,
} from "../src/preferences/audioSettings";

const setup: AudioDeviceSetup = {
  type: "Vibe Test",
  outputDevice: "Vibe Test",
  inputDevice: "Vibe Test",
  sampleRate: 48000,
  bufferSize: 256,
  inputChannels: ["Test In 1", "Test In 2"],
  outputChannels: ["Out 1", "Out 2"],
  inputLatencySamples: 48,
  outputLatencySamples: 96,
  isNull: true,
};

const devices: AudioDevices = {
  types: [
    { name: "Vibe Null", outputDevices: ["Vibe Null"], inputDevices: [], separateInputsAndOutputs: false },
    {
      name: "Vibe Test",
      outputDevices: ["Vibe Test"],
      inputDevices: ["Vibe Test"],
      separateInputsAndOutputs: false,
    },
    {
      name: "ALSA",
      outputDevices: ["A", "B"],
      inputDevices: ["Mic", "Line"],
      separateInputsAndOutputs: true,
    },
  ],
  current: setup,
  sampleRates: [44100, 48000],
  bufferSizes: [128, 256, 512],
};

describe("T-076 audio settings", () => {
  it("T-076 AC1 a buffer size change sends only bufferSize to audio.setDevice", () => {
    expect(setDeviceParams({ field: "bufferSize", value: 512 })).toEqual({ bufferSize: 512 });
    expect(setDeviceParams({ field: "sampleRate", value: 44100 })).toEqual({ sampleRate: 44100 });
    expect(setDeviceParams({ field: "type", value: "ALSA" })).toEqual({ type: "ALSA" });
    expect(setDeviceParams({ field: "outputDevice", value: "B" })).toEqual({ outputDevice: "B" });
    expect(setDeviceParams({ field: "inputDevice", value: "" })).toEqual({ inputDevice: "" });
  });

  it("T-076 latency: the reported device latency as is (it includes the buffer), in ms", () => {
    expect(latencyText(setup)).toEqual({
      buffer: "256 samples = 5.3 ms",
      input: "1.0 ms",
      output: "2.0 ms",
      overall: "3.0 ms",
    });
    expect(latencyText({ ...setup, sampleRate: 0 }).input).toBe("–");
  });

  it("T-076 input choices: no input first; a combined device offers only the open output", () => {
    expect(inputChoices(devices)).toEqual(["", "Vibe Test"]);
    const alsa = { ...devices, current: { ...setup, type: "ALSA", outputDevice: "A", inputDevice: "" } };
    expect(inputChoices(alsa)).toEqual(["", "Mic", "Line"]);
    const closed: AudioDevices = { types: devices.types, sampleRates: [], bufferSizes: [] };
    expect(inputChoices(closed)).toEqual([""]);
  });

  it("T-076 a select always contains the engine's current value", () => {
    expect(withCurrent([128, 512], 256)).toEqual([128, 256, 512]);
    expect(withCurrent([128, 512], 512)).toEqual([128, 512]);
    expect(withCurrent([], undefined)).toEqual([]);
  });

  it("T-076 sample rates read as kHz", () => {
    expect(formatSampleRate(44100)).toBe("44.1 kHz");
    expect(formatSampleRate(48000)).toBe("48 kHz");
    expect(formatSampleRate(88200)).toBe("88.2 kHz");
  });

  it("T-076 Ctrl/Cmd+, opens the preferences", () => {
    const key = { ctrlKey: true, metaKey: false, shiftKey: false, altKey: false, key: "," };
    expect(isPreferencesShortcut(key)).toBe(true);
    expect(isPreferencesShortcut({ ...key, ctrlKey: false, metaKey: true })).toBe(true);
    expect(isPreferencesShortcut({ ...key, shiftKey: true })).toBe(false);
    expect(isPreferencesShortcut({ ...key, ctrlKey: false })).toBe(false);
  });
});

describe("T-117 single-device types (ASIO)", () => {
  const asio: AudioDevices = {
    ...devices,
    types: [
      ...devices.types,
      {
        name: "ASIO",
        outputDevices: ["Focusrite USB ASIO", "ASIO4ALL v2"],
        inputDevices: ["Focusrite USB ASIO", "ASIO4ALL v2"],
        separateInputsAndOutputs: false,
      },
    ],
    current: {
      ...setup,
      type: "ASIO",
      outputDevice: "Focusrite USB ASIO",
      inputDevice: "Focusrite USB ASIO",
    },
  };

  it("T-117 AC3 a type without separate inputs gets one device selector", () => {
    expect(isSingleDeviceType(asio)).toBe(true);
    expect(isSingleDeviceType(devices)).toBe(true); // Vibe Test
    const alsa = { ...devices, current: { ...setup, type: "ALSA", outputDevice: "A", inputDevice: "" } };
    expect(isSingleDeviceType(alsa)).toBe(false);
    const closed: AudioDevices = { types: devices.types, sampleRates: [], bufferSizes: [] };
    expect(isSingleDeviceType(closed)).toBe(false);
  });

  it("T-117 AC3 changing the single device keeps its inputs on or off", () => {
    expect(setDeviceParams({ field: "device", value: "ASIO4ALL v2", withInputs: true })).toEqual({
      outputDevice: "ASIO4ALL v2",
      inputDevice: "ASIO4ALL v2",
    });
    expect(setDeviceParams({ field: "device", value: "ASIO4ALL v2", withInputs: false })).toEqual({
      outputDevice: "ASIO4ALL v2",
      inputDevice: "",
    });
  });

  it("T-117 AC3 the inputs switch is offered only if the device has inputs", () => {
    expect(singleDeviceHasInputs(asio)).toBe(true);
    const nullDevice = {
      ...devices,
      current: { ...setup, type: "Vibe Null", outputDevice: "Vibe Null", inputDevice: "" },
    };
    expect(singleDeviceHasInputs(nullDevice)).toBe(false);
  });
});
