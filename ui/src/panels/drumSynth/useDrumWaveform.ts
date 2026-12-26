// The waveform of a drum as the engine renders it (T-169, drumSynth.getWaveform), read again whenever a parameter that
// shapes it has changed: by the user, an agent, undo or a kit. During a drag each value the engine has taken asks for a
// new one, but at most one request is under way; changes meanwhile cause one more when it returns.
import type { DrumSynthDrum, DrumSynthGetWaveformResult } from "@vibe-daw/schema";
import { useEffect, useRef, useState } from "react";
import { type EngineClient, isTargetGone } from "../../engine/rpcClient";
import { usePanel } from "../panelContext";

/** More than two per pixel of a hit that fills the graph. */
const POINTS = 600;

/** The waveform, or null until the first answer. Render the caller with a key per drum. */
export function useDrumWaveform(
  drum: DrumSynthDrum,
  /** All parameters that change the waveform (not Pan). */
  parameterIds: readonly string[],
): DrumSynthGetWaveformResult | null {
  const { client, device, parameters, onError } = usePanel();
  const [waveform, setWaveform] = useState<DrumSynthGetWaveformResult | null>(null);
  const refresh = useRef<(() => void) | null>(null);
  const errorHandler = useRef(onError);
  useEffect(() => {
    errorHandler.current = onError;
  });

  useEffect(() => {
    const reader = readRepeatedly(client, device.id, drum, setWaveform, (reason) =>
      errorHandler.current(
        `Could not read the waveform: ${reason instanceof Error ? reason.message : String(reason)}`,
      ),
    );
    refresh.current = reader.refresh;
    // What was asked for while the connection was lost has got no answer.
    const offStatus = client.onStatus((status) => {
      if (status === "open") reader.refresh();
    });
    return () => {
      refresh.current = null;
      offStatus();
      reader.stop();
    };
  }, [client, device.id, drum]);

  const shape = parameterIds.map((id) => String(parameters.get(id)?.value)).join(" ");
  useEffect(() => refresh.current?.(), [client, device.id, drum, shape]);
  return waveform;
}

function readRepeatedly(
  client: EngineClient,
  deviceId: string,
  drum: DrumSynthDrum,
  onWaveform: (waveform: DrumSynthGetWaveformResult) => void,
  onError: (reason: unknown) => void,
): { refresh: () => void; stop: () => void } {
  let active = true;
  let inFlight = false;
  let again = false;
  const refresh = (): void => {
    if (inFlight) {
      again = true;
      return;
    }
    if (client.connectionStatus !== "open") return;
    inFlight = true;
    again = false;
    client
      .call("drumSynth.getWaveform", { deviceId, drum, points: POINTS })
      .then(
        (waveform) => {
          if (active) onWaveform(waveform);
        },
        (reason: unknown) => {
          // A removed device or a lost connection is no error of the drawing.
          if (active && !isTargetGone(reason) && client.connectionStatus === "open") onError(reason);
        },
      )
      .finally(() => {
        inFlight = false;
        if (active && again) refresh();
      });
  };
  return {
    refresh,
    stop: () => {
      active = false;
    },
  };
}
