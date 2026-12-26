// React state for the open project, derived only from the engine: an initial project.get on every
// (re)connect, then the snapshots carried by project.changed notifications (re-fetched when absent).
import type { Project } from "@vibe-daw/schema";
import { useCallback, useEffect, useRef, useState } from "react";
import { notifyShell } from "../shell/nativeShell";
import { opensAnotherProject, replacesProject } from "./projectReplacement";
import { type ConnectionStatus, EngineClient, RpcError } from "./rpcClient";

export interface EngineProjectState {
  client: EngineClient;
  status: ConnectionStatus;
  /** Open project, or null if none is open or it is not loaded yet. */
  project: Project | null;
  /** Last error from loading the project, for display. */
  error: string | null;
  /** For ProjectReplacementContext; up to date as soon as a notification has arrived, before React renders it. */
  projectReplacements: () => number;
  /** Changes when another project was opened, together with `project`; not with another version (T-166). */
  projectNumber: number;
}

export function useEngineProject(url: string): EngineProjectState {
  const [client, setClient] = useState(() => new EngineClient(url));
  const [status, setStatus] = useState<ConnectionStatus>(client.connectionStatus);
  const [project, setProject] = useState<Project | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [projectNumber, setProjectNumber] = useState(0);

  const replacements = useRef(0);
  const projectReplacements = useCallback(() => replacements.current, []);

  // A new URL means a new engine: replace the client (the effect below closes the old one and starts
  // the new one) and drop state that belonged to the previous engine. Constructing a client opens
  // nothing, so doing it during render is safe.
  if (client.url !== url) {
    const next = new EngineClient(url);
    setClient(next);
    setStatus(next.connectionStatus);
    setProject(null);
    setError(null);
    setProjectNumber(projectNumber + 1);
  }

  useEffect(() => {
    let active = true;
    // The folder of the audio files tells projects apart, also unsaved ones: a replacement while the connection was
    // lost is not reported.
    let audioFolder: string | undefined;
    const show = (snapshot: Project): void => {
      audioFolder = snapshot.audioFolder;
      setProject(snapshot);
    };
    // Responses and notifications arrive in the order the engine produced them on this socket, so
    // the last applied snapshot is always the newest one.
    const refresh = (): void => {
      client.call("project.get", {}).then(
        (snapshot) => {
          if (!active) return;
          if (audioFolder !== undefined && snapshot.audioFolder !== audioFolder) {
            replacements.current += 1;
            setProjectNumber((number) => number + 1);
          }
          show(snapshot);
          setError(null);
          notifyShell({ type: "projectLoaded", trackCount: snapshot.tracks.length });
        },
        (reason: unknown) => {
          if (!active) return;
          if (reason instanceof RpcError && reason.engineCode === "no_project") {
            setProject(null);
            setError(null);
          } else if (client.connectionStatus === "open") {
            const message = reason instanceof Error ? reason.message : String(reason);
            setError(message);
            notifyShell({ type: "error", message: `project.get failed: ${message}` });
          }
        },
      );
    };
    const offStatus = client.onStatus((next) => {
      setStatus(next);
      notifyShell({ type: "connectionStatus", status: next });
      if (next === "open") refresh();
    });
    const offChanged = client.onNotification("project.changed", (params) => {
      if (replacesProject(params.cause)) replacements.current += 1;
      if (opensAnotherProject(params.cause)) setProjectNumber((number) => number + 1);
      if (params.project !== undefined) show(params.project);
      else refresh();
    });
    client.start();
    return () => {
      active = false;
      offStatus();
      offChanged();
      client.close();
    };
  }, [client]);

  return { client, status, project, error, projectReplacements, projectNumber };
}
