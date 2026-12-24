// T-075: track input choices for the header's input selector, refusal messages of transport.record and
// the take-in-progress store.
import type { Track } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import { RpcError } from "../src/engine/rpcClient";
import { inputKey, inputOptions, stereoPairLabel } from "../src/recording/inputOptions";
import { RecordingStore } from "../src/recording/recordingStore";
import { recordFailureMessage, recordRefusalReason } from "../src/recording/recordRefusal";

function track(overrides: Partial<Track>): Track {
  return {
    id: "t1",
    name: "Track",
    kind: "audio",
    volumeDb: 0,
    pan: 0,
    muted: false,
    solo: false,
    clips: [],
    devices: [],
    sends: [],
    monitor: "auto",
    armed: false,
    ...overrides,
  } as Track;
}

const devices = {
  audioChannels: ["Test In 1", "Test In 2"],
  midiInputs: [
    { id: "virt-1", name: "Vibe Test MIDI In", enabled: true, controller: false },
    { id: "hw-2", name: "Keys", enabled: false, controller: false },
  ],
};

describe("T-075 input selector choices", () => {
  it("offers no input, the stereo pairs and every mono channel for an audio track", () => {
    const options = inputOptions(track({ kind: "audio" }), devices);
    expect(options.map((option) => option.fullLabel)).toEqual([
      "No input",
      "Test In 1/2",
      "Test In 1",
      "Test In 2",
    ]);
    // Shown short when every channel has the device's prefix, as in Ableton Live ("1/2").
    expect(options.map((option) => option.label)).toEqual(["No input", "1/2", "1", "2"]);
    expect(options[1]?.choice).toEqual({ audioChannels: ["Test In 1", "Test In 2"] });
    expect(options[0]?.choice).toEqual({});
  });

  it("offers no input, all MIDI inputs and the enabled MIDI inputs for a MIDI track", () => {
    const options = inputOptions(track({ kind: "midi" }), devices);
    expect(options.map((option) => option.label)).toEqual([
      "No input",
      "All MIDI inputs",
      "Vibe Test MIDI In",
    ]);
    expect(options[2]?.choice).toEqual({ midiInput: "virt-1" });
  });

  it("keeps the track's input in the list, marked unavailable, when the device lacks it", () => {
    const options = inputOptions(
      track({ kind: "audio", input: { audioChannels: ["In 3", "In 4"], available: false } }),
      devices,
    );
    const current = options.find((option) => option.value === inputKey({ audioChannels: ["In 3", "In 4"] }));
    expect(current).toMatchObject({ label: "In 3/4", available: false });
  });

  it("gives return tracks no input choices", () => {
    expect(inputOptions(track({ kind: "return" }), devices)).toEqual([]);
  });

  it("labels stereo pairs compactly", () => {
    expect(stereoPairLabel("Test In 1", "Test In 2")).toBe("Test In 1/2");
    expect(stereoPairLabel("Left", "Right")).toBe("Left + Right");
    expect(inputKey(undefined)).toBe("none");
    expect(inputKey({ midiInput: "all_midi_in" })).toBe("midi:all_midi_in");
  });
});

describe("T-075 record refusals", () => {
  it("explains nothing armed and loop on", () => {
    const nothingArmed = new RpcError(-32000, "not supported", {
      code: "not_supported",
      reason: "nothing_armed",
    });
    const loop = new RpcError(-32000, "not supported", { code: "not_supported", reason: "loop" });
    expect(recordRefusalReason(nothingArmed)).toBe("nothing_armed");
    expect(recordFailureMessage(nothingArmed)).toMatch(/^Nothing to record: arm a track/);
    expect(recordFailureMessage(loop)).toMatch(/^Loop recording is not supported: turn the loop off/);
    expect(recordRefusalReason(new Error("boom"))).toBeNull();
    expect(recordFailureMessage(new Error("boom"))).toBe("Could not start recording: boom");
  });
});

describe("T-075 take in progress", () => {
  it("returns each recorded track's take and notifies on change", () => {
    const store = new RecordingStore();
    let calls = 0;
    store.subscribe(() => calls++);
    store.set({ startBeat: 0, currentBeat: 1, takes: [{ trackId: "a", start: 0, end: 1 }] });
    expect(store.take("a")).toEqual({ trackId: "a", start: 0, end: 1 });
    expect(store.take("b")).toBeNull();
    store.set(null);
    expect(store.take("a")).toBeNull();
    expect(calls).toBe(2);
  });
});
