// Track header recording controls (T-075): the input devices the engine offers (for the input selector)
// and the track commands behind arm, input and monitor (track.setArmed / setInput / setMonitor, ADR-104).
// The headers show what the Track snapshot reports; the commands' results arrive with project.changed.
// Provided through a context, like the mixer, so the memoised track list does not pass it down.
import type { TrackMonitor } from "@vibe-daw/schema";
import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import type { RecordingStore } from "./recordingStore";
import type { InputChoice, InputDevices } from "./inputOptions";

/** Causes of project.changed after which the offered inputs may differ. */
const DEVICE_CAUSES = new Set(["audio.setDevice", "midi.setInputController", "midi.setInputEnabled"]);

export interface TrackRecording {
  /** Input devices of the engine; null until loaded. */
  devices: InputDevices | null;
  canEdit: boolean;
  /** The take in progress (growing clips). */
  progress: RecordingStore;
  /** Reads the device lists again (the selector does this when opened: devices can come and go). */
  refreshDevices(): void;
  setArmed(trackId: string, armed: boolean): void;
  setInput(trackId: string, choice: InputChoice): void;
  setMonitor(trackId: string, monitor: TrackMonitor): void;
}

export const TrackRecordingContext = createContext<TrackRecording | null>(null);

export function useTrackRecordingContext(): TrackRecording | null {
  return useContext(TrackRecordingContext);
}

function describe(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

export function useTrackRecording({
  client,
  status,
  canEdit,
  progress,
  onError,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  canEdit: boolean;
  progress: RecordingStore;
  onError: (message: string) => void;
}): TrackRecording {
  const [devices, setDevices] = useState<InputDevices | null>(null);
  const reload = useRef<() => void>(() => undefined);

  useEffect(() => {
    // While disconnected the last lists stay; a reconnect loads them again.
    if (status !== "open") return;
    let active = true;
    // Only the newest request's answer is applied.
    let sequence = 0;
    const load = (): void => {
      const mine = ++sequence;
      Promise.all([client.call("audio.getDevices", {}), client.call("midi.listInputs", {})]).then(
        ([audio, midi]) => {
          if (!active || mine !== sequence) return;
          setDevices({ audioChannels: audio.current?.inputChannels ?? [], midiInputs: midi.inputs });
        },
        () => undefined, // keep the last lists; the selector still shows the track's own input
      );
    };
    reload.current = load;
    const offChanged = client.onNotification("project.changed", ({ cause }) => {
      if (DEVICE_CAUSES.has(cause)) load();
    });
    load();
    return () => {
      active = false;
      offChanged();
      reload.current = () => undefined;
    };
  }, [client, status]);

  const refreshDevices = useCallback(() => reload.current(), []);
  const setArmed = useCallback(
    (trackId: string, armed: boolean): void => {
      client
        .call("track.setArmed", { trackId, armed })
        .catch((reason: unknown) =>
          onError(`Could not ${armed ? "arm" : "disarm"} the track: ${describe(reason)}`),
        );
    },
    [client, onError],
  );
  const setInput = useCallback(
    (trackId: string, choice: InputChoice): void => {
      client
        .call("track.setInput", { trackId, ...choice })
        .catch((reason: unknown) => onError(`Could not set the track input: ${describe(reason)}`));
    },
    [client, onError],
  );
  const setMonitor = useCallback(
    (trackId: string, monitor: TrackMonitor): void => {
      client
        .call("track.setMonitor", { trackId, monitor })
        .catch((reason: unknown) => onError(`Could not set monitoring: ${describe(reason)}`));
    },
    [client, onError],
  );

  return useMemo(
    () => ({ devices, canEdit, progress, refreshDevices, setArmed, setInput, setMonitor }),
    [devices, canEdit, progress, refreshDevices, setArmed, setInput, setMonitor],
  );
}
