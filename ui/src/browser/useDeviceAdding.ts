// Adding browser items to tracks (T-052). `useDeviceAdding` sends device.addInstrument / device.addEffect
// (one command, one undo step; the device arrives through project.changed like any change).
// `useDeviceDrop` makes track rows (header and lane) and the open device chain drop targets for items
// dragged from the browser: on a track the device goes at the end of its chain (an instrument replaces the
// track's instrument), on the device chain at the drop position.
import type { PluginInfo, Project } from "@vibe-daw/schema";
import { type RefObject, useCallback, useEffect, useRef } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { MASTER_ID } from "../mixer/meterStore";
import { MASTER_NAME } from "../mixer/MixerView";
import { type DeviceTarget, PLUGIN_DRAG_TYPE, draggedCategory, planDeviceAdd } from "./pluginCatalog";

/** Attribute set on the element under a valid drag, for the drop highlight. */
const DROP_ATTRIBUTE = "data-device-drop";

/** Track or master `channelId` as a place for devices, or null if it does not exist. */
export function deviceTargetOf(project: Project | null, channelId: string): DeviceTarget | null {
  if (project === null) return null;
  if (channelId === MASTER_ID) {
    return { channelId, kind: "master", name: MASTER_NAME, devices: project.master.devices };
  }
  const track = project.tracks.find((candidate) => candidate.id === channelId);
  return track === undefined
    ? null
    : { channelId, kind: track.kind, name: track.name, devices: track.devices };
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

export type AddDevice = (pluginId: string, channelId: string, index?: number) => void;

export function useDeviceAdding({
  client,
  project,
  plugins,
  canEdit,
  onError,
  onAdded,
}: {
  client: EngineClient;
  project: Project | null;
  plugins: readonly PluginInfo[];
  canEdit: boolean;
  onError: (message: string) => void;
  /** Called after the engine added the device (e.g. to show the channel's device chain). */
  onAdded: (channelId: string) => void;
}): AddDevice {
  const latest = useRef({ client, project, plugins, canEdit, onError, onAdded });
  useEffect(() => {
    latest.current = { client, project, plugins, canEdit, onError, onAdded };
  });
  return useCallback((pluginId, channelId, index) => {
    const {
      client: engine,
      project: current,
      plugins: catalogue,
      canEdit: editable,
      onError: report,
    } = latest.current;
    const plugin = catalogue.find((entry) => entry.id === pluginId);
    const target = deviceTargetOf(current, channelId);
    if (!editable || plugin === undefined || target === null) {
      report("Could not add the device: no project or track");
      return;
    }
    const plan = planDeviceAdd(plugin, target, catalogue, index);
    if ("error" in plan) {
      report(plan.error);
      return;
    }
    // Two branches so each call is checked against its own command's params type.
    const call =
      plan.method === "device.addInstrument"
        ? engine.call(plan.method, plan.params)
        : engine.call(plan.method, plan.params);
    call
      .then(() => latest.current.onAdded(channelId))
      .catch((reason: unknown) => report(`Could not add ${plugin.name}: ${errorText(reason)}`));
  }, []);
}

interface DropSpot {
  element: HTMLElement;
  channelId: string;
  /** Position in the device chain, or undefined for the end. */
  index?: number;
}

/** The drop target under the event: a device chain (with position) or a track row. */
function dropSpotOf(event: DragEvent): DropSpot | null {
  const element = event.target instanceof Element ? event.target : null;
  const chain = element?.closest<HTMLElement>("[data-device-drop-channel]");
  const chainId = chain?.dataset["deviceDropChannel"];
  if (chain && chainId !== undefined) {
    const device = element?.closest<HTMLElement>("[data-device-index]");
    const deviceIndex = Number(device?.dataset["deviceIndex"]);
    if (device === null || device === undefined || !Number.isInteger(deviceIndex)) {
      return { element: chain, channelId: chainId };
    }
    const box = device.getBoundingClientRect();
    const after = event.clientX > box.left + box.width / 2;
    return { element: chain, channelId: chainId, index: deviceIndex + (after ? 1 : 0) };
  }
  const row = element?.closest<HTMLElement>("li[data-track-id]");
  const trackId = row?.dataset["trackId"];
  return row && trackId !== undefined ? { element: row, channelId: trackId } : null;
}

export function useDeviceDrop({
  containerRef,
  project,
  canEdit,
  addDevice,
}: {
  containerRef: RefObject<HTMLElement | null>;
  project: Project | null;
  canEdit: boolean;
  addDevice: AddDevice;
}): void {
  const latest = useRef({ project, canEdit, addDevice });
  useEffect(() => {
    latest.current = { project, canEdit, addDevice };
  });

  useEffect(() => {
    const container = containerRef.current;
    if (container === null) return;
    let highlighted: HTMLElement | null = null;
    const highlight = (element: HTMLElement | null): void => {
      if (highlighted === element) return;
      highlighted?.removeAttribute(DROP_ATTRIBUTE);
      element?.setAttribute(DROP_ATTRIBUTE, "true");
      highlighted = element;
    };
    /** The spot if the dragged browser item may go there (instruments only on MIDI tracks). */
    const acceptedSpot = (event: DragEvent): DropSpot | null => {
      const category = draggedCategory(Array.from(event.dataTransfer?.types ?? []));
      if (category === null || !latest.current.canEdit) return null;
      const spot = dropSpotOf(event);
      if (spot === null) return null;
      const target = deviceTargetOf(latest.current.project, spot.channelId);
      if (target === null || (category === "instrument" && target.kind !== "midi")) return null;
      return spot;
    };
    const onDragOver = (event: DragEvent): void => {
      if (draggedCategory(Array.from(event.dataTransfer?.types ?? [])) === null) return;
      const spot = acceptedSpot(event);
      highlight(spot?.element ?? null);
      if (spot === null) return;
      event.preventDefault();
      if (event.dataTransfer) event.dataTransfer.dropEffect = "copy";
    };
    const onDragLeave = (event: DragEvent): void => {
      const next = event.relatedTarget instanceof Node ? event.relatedTarget : null;
      if (next === null || !container.contains(next)) highlight(null);
    };
    const onDrop = (event: DragEvent): void => {
      const spot = acceptedSpot(event);
      highlight(null);
      if (spot === null) return;
      const pluginId = event.dataTransfer?.getData(PLUGIN_DRAG_TYPE) ?? "";
      if (pluginId === "") return;
      event.preventDefault();
      latest.current.addDevice(pluginId, spot.channelId, spot.index);
    };
    const onDragEnd = (): void => highlight(null);
    container.addEventListener("dragover", onDragOver);
    container.addEventListener("dragleave", onDragLeave);
    container.addEventListener("drop", onDrop);
    window.addEventListener("dragend", onDragEnd, true);
    return () => {
      highlight(null);
      container.removeEventListener("dragover", onDragOver);
      container.removeEventListener("dragleave", onDragLeave);
      container.removeEventListener("drop", onDrop);
      window.removeEventListener("dragend", onDragEnd, true);
    };
  }, [containerRef]);
}
