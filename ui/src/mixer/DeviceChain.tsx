// Device chain view of a track, a return track or the master in the detail panel (T-056, T-053; Ableton's
// device view): the channel's devices left to right in signal-flow order. Each device has a title bar with
// an on/off (bypass) toggle, a fold button, its name and a remove button; folded devices shrink to a narrow
// strip. Dragging a title bar reorders the chain (one device.move on drop); with a device focused,
// Alt+ArrowLeft/Right moves it and Delete removes it. One command per action, so one undo step. The list
// comes from the project snapshot, so devices an agent adds, moves or changes appear live. Folding is view
// state (useDeviceFolding). A MIDI track's instrument stays first (ADR-063): it has no drag handle and
// effects cannot be moved in front of it. T-054: an expanded device shows its presets, an "Edit" button
// for the plugin window and its parameters (DevicePanel).
// T-052: the chain is a drop target for items dragged from the browser (useDeviceDrop):
// data-device-drop-channel marks it, data-device-index each device.
import type { Device, PluginInfo, Project } from "@vibe-daw/schema";
import {
  type KeyboardEvent as ReactKeyboardEvent,
  type PointerEvent as ReactPointerEvent,
  useEffect,
  useRef,
  useState,
} from "react";
import { deviceTargetOf } from "../browser/useDeviceAdding";
import { firstIsInstrument } from "../browser/pluginCatalog";
import { DevicePanel } from "../devices/DevicePanel";
import type { EditorAvailability } from "../devices/useEditorAvailability";
import type { EngineClient } from "../engine/rpcClient";
import { panelDefinitionOf } from "../panels/panelRegistry";
import type { TransportStore } from "../transport/transportStore";
import { type ReorderMarker, keyboardTarget, reorderMarker, reorderTarget } from "./deviceChainModel";

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

const NO_DEVICES: readonly Device[] = [];

/** Pointer travel (px) before a press on a title bar becomes a drag. */
const DRAG_THRESHOLD_PX = 4;

interface DragState {
  deviceId: string;
  pointerId: number;
  startX: number;
  active: boolean;
}

export function DeviceChain({
  client,
  project,
  channelId,
  plugins,
  canEdit,
  editors,
  transport,
  collapsed,
  onToggleCollapsed,
  takeFocus,
  onClose,
  onError,
}: {
  client: EngineClient;
  project: Project | null;
  /** Track id or MASTER_ID. */
  channelId: string;
  /** The plugin catalogue: tells whether a MIDI track's first device is its instrument. */
  plugins: readonly PluginInfo[];
  canEdit: boolean;
  /** Which devices can open a plugin window (T-054). */
  editors: EditorAvailability;
  /** Tempo and sample rate for the graphical panels (T-163). */
  transport: TransportStore;
  /** Ids of the folded devices. */
  collapsed: ReadonlySet<string>;
  onToggleCollapsed: (deviceId: string) => void;
  /** True once when the chain was opened from the keyboard or a button: it then takes the focus. */
  takeFocus: () => boolean;
  onClose: () => void;
  onError: (message: string) => void;
}) {
  const regionRef = useRef<HTMLElement>(null);
  const listRef = useRef<HTMLOListElement>(null);
  const drag = useRef<DragState | null>(null);
  const [dragged, setDragged] = useState<{ deviceId: string; marker: ReorderMarker | null } | null>(null);
  // Device moved from the keyboard: it keeps the focus after the chain is re-rendered in the new order.
  const refocus = useRef<string | null>(null);
  useEffect(() => {
    if (takeFocus()) regionRef.current?.focus();
  }, [takeFocus, channelId]);

  const target = deviceTargetOf(project, channelId);
  const devices = target?.devices ?? NO_DEVICES;
  useEffect(() => {
    const deviceId = refocus.current;
    if (deviceId === null) return;
    const element = listRef.current?.querySelector<HTMLElement>(`[data-device-id="${CSS.escape(deviceId)}"]`);
    if (element !== null && element !== undefined && document.activeElement !== element) element.focus();
  }, [devices]);

  if (target === null) {
    return <p className="panel-hint">The track was deleted.</p>;
  }
  const firstMovable = firstIsInstrument(target, plugins) ? 1 : 0;
  const run = (label: string, call: Promise<unknown>): void => {
    call.catch((reason: unknown) => onError(`${label}: ${errorText(reason)}`));
  };
  const move = (deviceId: string, index: number): void =>
    run("Could not move the device", client.call("device.move", { deviceId, index }));
  const remove = (deviceId: string): void =>
    run("Could not remove the device", client.call("device.remove", { deviceId }));

  /** The dragged device's index and drop index at `clientX`, against the current devices. */
  const aim = (deviceId: string, clientX: number): { from: number; to: number } | null => {
    const from = devices.findIndex((device) => device.id === deviceId);
    if (from < 0) return null;
    const boxes = Array.from(listRef.current?.children ?? [], (element) => {
      const box = element.getBoundingClientRect();
      return { left: box.left, width: box.width };
    });
    return { from, to: reorderTarget(boxes, from, clientX, firstMovable) };
  };
  const endDrag = (): void => {
    drag.current = null;
    setDragged(null);
  };
  const onTitlePointerDown = (event: ReactPointerEvent<HTMLElement>, deviceId: string): void => {
    if (event.button !== 0 || !canEdit) return;
    if (event.target instanceof Element && event.target.closest("button") !== null) return;
    drag.current = { deviceId, pointerId: event.pointerId, startX: event.clientX, active: false };
    event.currentTarget.setPointerCapture(event.pointerId);
  };
  const onTitlePointerMove = (event: ReactPointerEvent<HTMLElement>): void => {
    const state = drag.current;
    if (state === null || state.pointerId !== event.pointerId) return;
    if (!state.active && Math.abs(event.clientX - state.startX) < DRAG_THRESHOLD_PX) return;
    state.active = true;
    const aimed = aim(state.deviceId, event.clientX);
    if (aimed === null) {
      endDrag();
      return;
    }
    setDragged({ deviceId: state.deviceId, marker: reorderMarker(aimed.from, aimed.to) });
  };
  const onTitlePointerUp = (event: ReactPointerEvent<HTMLElement>): void => {
    const state = drag.current;
    if (state === null || state.pointerId !== event.pointerId) return;
    endDrag();
    if (!state.active) return;
    // Aim again: an agent may have changed the chain since the last pointer move.
    const aimed = aim(state.deviceId, event.clientX);
    if (aimed !== null && aimed.to !== aimed.from) move(state.deviceId, aimed.to);
  };
  const onDeviceKeyDown = (event: ReactKeyboardEvent<HTMLElement>, index: number, deviceId: string): void => {
    if (event.target !== event.currentTarget || !canEdit) return;
    const plain = !event.ctrlKey && !event.metaKey && !event.altKey && !event.shiftKey;
    if (plain && (event.key === "Delete" || event.key === "Backspace")) {
      event.preventDefault();
      if (!event.repeat) remove(deviceId);
      return;
    }
    const onlyAlt = event.altKey && !event.ctrlKey && !event.metaKey && !event.shiftKey;
    if (!onlyAlt || (event.key !== "ArrowLeft" && event.key !== "ArrowRight")) return;
    event.preventDefault();
    const to = keyboardTarget(index, event.key === "ArrowLeft" ? -1 : 1, devices.length, firstMovable);
    if (to === null) return;
    refocus.current = deviceId;
    move(deviceId, to);
  };

  return (
    <section
      ref={regionRef}
      className="device-chain"
      aria-label={`${target.name} devices`}
      data-testid={`device-chain-${channelId}`}
      data-device-drop-channel={channelId}
      tabIndex={-1}
    >
      <div className="device-chain-header">
        <h3 className="device-chain-title">{target.name}</h3>
        <button type="button" className="device-chain-close" onClick={onClose} aria-label="Close devices">
          Close
        </button>
      </div>
      {devices.length === 0 ? (
        <p className="panel-hint">No devices on {target.name}. Drag one here from the browser.</p>
      ) : (
        <ol className="device-list" ref={listRef}>
          {devices.map((device, index) => {
            const folded = collapsed.has(device.id);
            const movable = index >= firstMovable;
            const marker = dragged?.marker?.index === index ? dragged.marker.edge : undefined;
            return (
              <li
                key={device.id}
                data-device-index={index}
                data-device-id={device.id}
                className="device"
                data-testid={`device-${device.id}`}
                data-bypassed={device.bypassed}
                data-collapsed={folded}
                data-graphical={panelDefinitionOf(device) === null ? undefined : true}
                data-dragging={dragged?.deviceId === device.id ? "true" : undefined}
                data-drop-edge={marker}
                tabIndex={0}
                aria-label={device.name}
                aria-roledescription="device"
                aria-keyshortcuts={movable ? "Delete Alt+ArrowLeft Alt+ArrowRight" : "Delete"}
                onKeyDown={(event) => onDeviceKeyDown(event, index, device.id)}
                onBlur={() => {
                  if (refocus.current === device.id) refocus.current = null;
                }}
              >
                <div
                  className="device-title"
                  data-movable={movable && canEdit}
                  title={
                    movable
                      ? "Drag to reorder, double-click to fold"
                      : "The instrument stays first; double-click to fold"
                  }
                  onPointerDown={movable ? (event) => onTitlePointerDown(event, device.id) : undefined}
                  onPointerMove={onTitlePointerMove}
                  onPointerUp={onTitlePointerUp}
                  onPointerCancel={endDrag}
                  onLostPointerCapture={() => {
                    if (drag.current?.deviceId === device.id) endDrag();
                  }}
                  onDoubleClick={(event) => {
                    if (event.target instanceof Element && event.target.closest("button") !== null) return;
                    onToggleCollapsed(device.id);
                  }}
                >
                  <button
                    type="button"
                    className="device-power"
                    aria-label={`${device.name} on`}
                    aria-pressed={!device.bypassed}
                    title={device.bypassed ? "Turn on" : "Bypass"}
                    disabled={!canEdit}
                    onClick={() =>
                      run(
                        "Could not bypass the device",
                        client.call("device.setBypass", { deviceId: device.id, bypassed: !device.bypassed }),
                      )
                    }
                  />
                  <button
                    type="button"
                    className="device-fold"
                    aria-label={`Show ${device.name} panel`}
                    aria-expanded={!folded}
                    title={folded ? "Expand" : "Fold"}
                    onClick={() => onToggleCollapsed(device.id)}
                  >
                    {folded ? "▸" : "▾"}
                  </button>
                  <span className="device-name">{device.name}</span>
                  <button
                    type="button"
                    className="device-remove"
                    aria-label={`Remove ${device.name}`}
                    title="Remove (Delete)"
                    disabled={!canEdit}
                    onClick={() => remove(device.id)}
                  >
                    ×
                  </button>
                </div>
                {folded ? null : (
                  <DevicePanel
                    client={client}
                    device={device}
                    trackId={channelId}
                    canEdit={canEdit}
                    editors={editors}
                    transport={transport}
                    onError={onError}
                  />
                )}
              </li>
            );
          })}
        </ol>
      )}
    </section>
  );
}
