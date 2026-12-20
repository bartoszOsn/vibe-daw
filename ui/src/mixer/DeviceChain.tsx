// Device chain of a track, a return track or the master in the detail view (T-056): a simple list of the
// channel's devices in signal-flow order, each with an on/off (bypass) toggle and a remove button. One
// command per click (device.setBypass / device.remove), so one undo step. The list comes from the project
// snapshot, so devices an agent adds or changes appear live. T-052: the chain is a drop target for items
// dragged from the browser (useDeviceDrop): data-device-drop-channel marks it, data-device-index each device.
import type { Device, Project } from "@vibe-daw/schema";
import { useEffect, useRef } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { MASTER_ID } from "./meterStore";
import { MASTER_NAME } from "./MixerView";

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** The channel's name and devices, or null if it no longer exists. */
function findChannel(
  project: Project | null,
  channelId: string,
): { name: string; devices: readonly Device[] } | null {
  if (project === null) return null;
  if (channelId === MASTER_ID) return { name: MASTER_NAME, devices: project.master.devices };
  const track = project.tracks.find((candidate) => candidate.id === channelId);
  return track === undefined ? null : { name: track.name, devices: track.devices };
}

export function DeviceChain({
  client,
  project,
  channelId,
  canEdit,
  takeFocus,
  onClose,
  onError,
}: {
  client: EngineClient;
  project: Project | null;
  /** Track id or MASTER_ID. */
  channelId: string;
  canEdit: boolean;
  /** True once when the chain was opened from the keyboard or a button: it then takes the focus. */
  takeFocus: () => boolean;
  onClose: () => void;
  onError: (message: string) => void;
}) {
  const regionRef = useRef<HTMLElement>(null);
  useEffect(() => {
    if (takeFocus()) regionRef.current?.focus();
  }, [takeFocus, channelId]);

  const channel = findChannel(project, channelId);
  if (channel === null) {
    return <p className="panel-hint">The track was deleted.</p>;
  }
  const run = (label: string, call: Promise<unknown>): void => {
    call.catch((reason: unknown) => onError(`${label}: ${errorText(reason)}`));
  };
  return (
    <section
      ref={regionRef}
      className="device-chain"
      aria-label={`${channel.name} devices`}
      data-testid={`device-chain-${channelId}`}
      data-device-drop-channel={channelId}
      tabIndex={-1}
    >
      <div className="device-chain-header">
        <h3 className="device-chain-title">{channel.name}</h3>
        <button type="button" className="device-chain-close" onClick={onClose} aria-label="Close devices">
          Close
        </button>
      </div>
      {channel.devices.length === 0 ? (
        <p className="panel-hint">No devices on {channel.name}. Drag one here from the browser.</p>
      ) : (
        <ol className="device-list">
          {channel.devices.map((device, index) => (
            <li
              key={device.id}
              data-device-index={index}
              className="device"
              data-testid={`device-${device.id}`}
              data-bypassed={device.bypassed}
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
              <span className="device-name">{device.name}</span>
              <button
                type="button"
                className="device-remove"
                aria-label={`Remove ${device.name}`}
                title="Remove"
                disabled={!canEdit}
                onClick={() =>
                  run("Could not remove the device", client.call("device.remove", { deviceId: device.id }))
                }
              >
                ×
              </button>
            </li>
          ))}
        </ol>
      )}
    </section>
  );
}
