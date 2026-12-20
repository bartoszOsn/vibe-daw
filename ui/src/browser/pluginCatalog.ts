// Device browser model (T-052): the plugin catalogue (plugins.list) split into the browser's categories,
// the search filter, and which command adds a catalogue item to a track or the master. Pure functions,
// shared by the sidebar (double-click / Enter) and the drag-and-drop targets.
import type { Device, PluginInfo, TrackKind } from "@vibe-daw/schema";

export type BrowserCategoryId = "instruments" | "effects" | "plugins";

export interface BrowserSection {
  id: BrowserCategoryId;
  label: string;
  /** The catalogue items of this category that match the search, in catalogue order. */
  items: PluginInfo[];
  /** Number of items in the category before searching. */
  total: number;
}

const categoryLabels: Record<BrowserCategoryId, string> = {
  instruments: "Instruments",
  effects: "Audio Effects",
  plugins: "Plugins",
};

/** Ableton-style categories: built-in instruments and effects, then every scanned plugin (VST3). */
export function categoryOf(plugin: PluginInfo): BrowserCategoryId {
  if (!plugin.builtIn) return "plugins";
  return plugin.category === "instrument" ? "instruments" : "effects";
}

/** Case-insensitive search on the plugin name; every whitespace-separated word must occur. */
export function matchesSearch(plugin: PluginInfo, query: string): boolean {
  const words = query
    .toLowerCase()
    .split(/\s+/)
    .filter((word) => word.length > 0);
  const name = plugin.name.toLowerCase();
  return words.every((word) => name.includes(word));
}

/** The three browser sections with the items matching `query` (all items for an empty query). */
export function browserSections(plugins: readonly PluginInfo[], query: string): BrowserSection[] {
  return (Object.keys(categoryLabels) as BrowserCategoryId[]).map((id) => {
    const inCategory = plugins.filter((plugin) => categoryOf(plugin) === id);
    return {
      id,
      label: categoryLabels[id],
      items: inCategory.filter((plugin) => matchesSearch(plugin, query)),
      total: inCategory.length,
    };
  });
}

/** Where a device goes: a track (by kind) or the master, with its current device chain. */
export interface DeviceTarget {
  channelId: string;
  /** Track kind, or "master". */
  kind: TrackKind | "master";
  name: string;
  devices: readonly Device[];
}

/**
 * True if the first device of `target` is a MIDI track's instrument, which always stays first (ADR-063).
 * A first device missing from `catalogue` counts as an instrument (the engine has the final word).
 */
export function firstIsInstrument(
  target: Pick<DeviceTarget, "kind" | "devices">,
  catalogue: readonly PluginInfo[],
): boolean {
  const first = target.devices[0];
  return (
    target.kind === "midi" &&
    first !== undefined &&
    catalogue.find((entry) => entry.id === first.pluginId)?.category !== "effect"
  );
}

/** The command that adds a catalogue item to a target, or why it cannot go there. */
export type DeviceAddPlan =
  | { method: "device.addInstrument"; params: { trackId: string; pluginId: string } }
  | { method: "device.addEffect"; params: { trackId: string; pluginId: string; index?: number } }
  | { error: string };

/**
 * Plans adding `plugin` to `target`. An instrument goes on a MIDI track (replacing its instrument, as
 * device.addInstrument does); an effect goes on any track or the master, at `index` in the chain (kept
 * behind the track's instrument) or at the end. `catalogue` tells whether the chain's first device is an
 * instrument.
 */
export function planDeviceAdd(
  plugin: PluginInfo,
  target: DeviceTarget,
  catalogue: readonly PluginInfo[],
  index?: number,
): DeviceAddPlan {
  const trackId = target.channelId;
  if (plugin.category === "instrument") {
    if (target.kind !== "midi") {
      return { error: `${plugin.name} is an instrument: add it to a MIDI track, not to ${target.name}` };
    }
    return { method: "device.addInstrument", params: { trackId, pluginId: plugin.id } };
  }
  if (index === undefined) return { method: "device.addEffect", params: { trackId, pluginId: plugin.id } };
  const clamped = Math.min(
    Math.max(index, firstIsInstrument(target, catalogue) ? 1 : 0),
    target.devices.length,
  );
  return { method: "device.addEffect", params: { trackId, pluginId: plugin.id, index: clamped } };
}

/** Drag data: the catalogue id, plus a type that tells the category while dragging (getData is not
 * readable before the drop). */
export const PLUGIN_DRAG_TYPE = "application/x-vibe-plugin";
export const pluginCategoryDragType = (category: PluginInfo["category"]): string =>
  `application/x-vibe-plugin-${category}`;

/** The dragged item's category from the drag's types, or null if the drag is not a browser item. */
export function draggedCategory(types: readonly string[]): PluginInfo["category"] | null {
  if (!types.includes(PLUGIN_DRAG_TYPE)) return null;
  if (types.includes(pluginCategoryDragType("instrument"))) return "instrument";
  if (types.includes(pluginCategoryDragType("effect"))) return "effect";
  return null;
}
