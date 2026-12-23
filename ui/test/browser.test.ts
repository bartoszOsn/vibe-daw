// T-052: device browser model - categories, search, and which command adds an item where.
import type { Device, PluginInfo } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import {
  browserSections,
  categoryOf,
  draggedCategory,
  matchesSearch,
  PLUGIN_DRAG_TYPE,
  planDeviceAdd,
  pluginCategoryDragType,
  type DeviceTarget,
} from "../src/browser/pluginCatalog";

const builtin = (id: string, name: string, category: PluginInfo["category"]): PluginInfo => ({
  id,
  name,
  vendor: "Vibe DAW",
  format: "builtin",
  category,
  builtIn: true,
});
const vst3 = (id: string, name: string, category: PluginInfo["category"]): PluginInfo => ({
  id,
  name,
  vendor: "Vibe DAW Tests",
  format: "vst3",
  category,
  builtIn: false,
  path: `/plugins/${name}.vst3`,
});

const synth = builtin("synth", "Synth", "instrument");
const eq = builtin("eq", "EQ", "effect");
const reverb = builtin("reverb", "Reverb", "effect");
const testGain = vst3("vst3:00000001", "VibeTestGain", "effect");
const testSynth = vst3("vst3:00000002", "VibeTestSynth", "instrument");
const catalogue = [synth, eq, reverb, testGain, testSynth];

const device = (id: string, pluginId: string): Device => ({
  id,
  kind: pluginId.startsWith("vst3:") ? "vst3" : "builtin",
  pluginId,
  name: pluginId,
  bypassed: false,
});
const target = (kind: DeviceTarget["kind"], devices: Device[] = []): DeviceTarget => ({
  channelId: kind === "master" ? "master" : "7",
  kind,
  name: "Track",
  devices,
});

describe("T-052 browser categories and search", () => {
  it("puts built-in instruments, built-in effects and scanned plugins in their categories", () => {
    expect(categoryOf(synth)).toBe("instruments");
    expect(categoryOf(eq)).toBe("effects");
    expect(categoryOf(testGain)).toBe("plugins");
    expect(categoryOf(testSynth)).toBe("plugins");
    const sections = browserSections(catalogue, "");
    expect(sections.map((section) => section.label)).toEqual(["Instruments", "Audio Effects", "Plugins"]);
    expect(sections.map((section) => section.items.map((item) => item.id))).toEqual([
      ["synth"],
      ["eq", "reverb"],
      ["vst3:00000001", "vst3:00000002"],
    ]);
  });

  it("T-052 AC1 searching gain keeps VibeTestGain and drops everything else", () => {
    const sections = browserSections(catalogue, "gain");
    expect(sections.flatMap((section) => section.items.map((item) => item.name))).toEqual(["VibeTestGain"]);
    expect(sections.map((section) => section.total)).toEqual([1, 2, 2]);
  });

  it("matches case-insensitively and needs every word", () => {
    expect(matchesSearch(testGain, "GAIN")).toBe(true);
    expect(matchesSearch(testGain, "  vibe   gain ")).toBe(true);
    expect(matchesSearch(testGain, "vibe synth")).toBe(false);
    expect(matchesSearch(eq, "")).toBe(true);
  });
});

describe("T-052 adding a browser item", () => {
  it("adds an instrument to a MIDI track with device.addInstrument", () => {
    expect(planDeviceAdd(synth, target("midi"), catalogue)).toEqual({
      method: "device.addInstrument",
      params: { trackId: "7", pluginId: "synth" },
    });
  });

  it("refuses an instrument on an audio track, a return track or the master", () => {
    for (const kind of ["audio", "return", "master"] as const) {
      expect(planDeviceAdd(testSynth, target(kind), catalogue)).toHaveProperty("error");
    }
  });

  it("adds an effect at the end by default, on any track and the master", () => {
    for (const kind of ["midi", "audio", "return", "master"] as const) {
      expect(planDeviceAdd(reverb, target(kind), catalogue)).toEqual({
        method: "device.addEffect",
        params: { trackId: kind === "master" ? "master" : "7", pluginId: "reverb" },
      });
    }
  });

  it("keeps an effect dropped in a device chain behind the instrument and within the chain", () => {
    const chain = target("midi", [device("1", "synth"), device("2", "eq")]);
    const indexFor = (index: number): unknown => {
      const plan = planDeviceAdd(testGain, chain, catalogue, index);
      return "params" in plan && "index" in plan.params ? plan.params.index : undefined;
    };
    expect(indexFor(0)).toBe(1);
    expect(indexFor(1)).toBe(1);
    expect(indexFor(2)).toBe(2);
    expect(indexFor(9)).toBe(2);
    const effectsOnly = target("audio", [device("1", "eq")]);
    const plan = planDeviceAdd(reverb, effectsOnly, catalogue, 0);
    expect(plan).toEqual({
      method: "device.addEffect",
      params: { trackId: "7", pluginId: "reverb", index: 0 },
    });
  });

  it("tells the dragged category from the drag types", () => {
    expect(draggedCategory([PLUGIN_DRAG_TYPE, pluginCategoryDragType("instrument")])).toBe("instrument");
    expect(draggedCategory([PLUGIN_DRAG_TYPE, pluginCategoryDragType("effect")])).toBe("effect");
    expect(draggedCategory(["Files"])).toBeNull();
    expect(draggedCategory([pluginCategoryDragType("effect")])).toBeNull();
  });
});
