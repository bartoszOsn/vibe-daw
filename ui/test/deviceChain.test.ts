// T-053: device chain view model - drop index and marker for dragging a device, keyboard moves, and the
// "instrument stays first" rule shared with the browser.
import type { Device, PluginInfo } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import { firstIsInstrument } from "../src/browser/pluginCatalog";
import { keyboardTarget, reorderMarker, reorderTarget } from "../src/mixer/deviceChainModel";

// Four devices, 100 px wide with 10 px gaps: centres at 50, 160, 270, 380.
const boxes = [0, 110, 220, 330].map((left) => ({ left, width: 100 }));

describe("T-053 reorder target of a dragged device", () => {
  it("drops before the device whose centre is right of the pointer", () => {
    // Device 3 dragged to the far left, between 0 and 1, between 1 and 2.
    expect(reorderTarget(boxes, 3, 10, 0)).toBe(0);
    expect(reorderTarget(boxes, 3, 100, 0)).toBe(1);
    expect(reorderTarget(boxes, 3, 200, 0)).toBe(2);
    // Over its own position it stays.
    expect(reorderTarget(boxes, 3, 400, 0)).toBe(3);
  });

  it("counts the gaps behind the device's own position one less", () => {
    expect(reorderTarget(boxes, 0, 10, 0)).toBe(0);
    expect(reorderTarget(boxes, 0, 100, 0)).toBe(0);
    expect(reorderTarget(boxes, 0, 200, 0)).toBe(1);
    expect(reorderTarget(boxes, 0, 300, 0)).toBe(2);
    expect(reorderTarget(boxes, 0, 1000, 0)).toBe(3);
  });

  it("keeps effects behind a first instrument", () => {
    expect(reorderTarget(boxes, 2, -50, 1)).toBe(1);
    expect(reorderTarget(boxes, 2, 1000, 1)).toBe(3);
  });

  it("marks the edge the device will be inserted at", () => {
    expect(reorderMarker(2, 2)).toBeNull();
    expect(reorderMarker(3, 1)).toEqual({ index: 1, edge: "before" });
    expect(reorderMarker(0, 2)).toEqual({ index: 2, edge: "after" });
  });
});

describe("T-053 keyboard moves", () => {
  it("moves one step within the chain and never in front of the instrument", () => {
    expect(keyboardTarget(2, -1, 4, 0)).toBe(1);
    expect(keyboardTarget(2, 1, 4, 0)).toBe(3);
    expect(keyboardTarget(0, -1, 4, 0)).toBeNull();
    expect(keyboardTarget(3, 1, 4, 0)).toBeNull();
    expect(keyboardTarget(1, -1, 4, 1)).toBeNull();
    expect(keyboardTarget(0, 1, 4, 1)).toBeNull();
  });
});

describe("T-053 first device is an instrument", () => {
  const plugin = (id: string, category: PluginInfo["category"]): PluginInfo => ({
    id,
    name: id,
    vendor: "Vibe DAW",
    format: "builtin",
    category,
    builtIn: true,
  });
  const catalogue = [plugin("synth", "instrument"), plugin("reverb", "effect")];
  const device = (pluginId: string): Device => ({
    id: pluginId,
    kind: "builtin",
    pluginId,
    name: pluginId,
    bypassed: false,
  });

  it("only on MIDI tracks whose first device is not a known effect", () => {
    expect(firstIsInstrument({ kind: "midi", devices: [device("synth")] }, catalogue)).toBe(true);
    expect(firstIsInstrument({ kind: "midi", devices: [device("reverb")] }, catalogue)).toBe(false);
    expect(firstIsInstrument({ kind: "midi", devices: [device("unknown")] }, catalogue)).toBe(true);
    expect(firstIsInstrument({ kind: "midi", devices: [] }, catalogue)).toBe(false);
    expect(firstIsInstrument({ kind: "audio", devices: [device("synth")] }, catalogue)).toBe(false);
    expect(firstIsInstrument({ kind: "master", devices: [device("synth")] }, catalogue)).toBe(false);
  });
});
