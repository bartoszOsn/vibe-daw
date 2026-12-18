import type { TrackKind } from "@vibe-daw/schema";
import { useState } from "react";
import { ConnectionIndicator } from "./components/ConnectionIndicator";
import { TrackList } from "./components/TrackList";
import { Transport } from "./components/Transport";
import { useEngineProject } from "./engine/useEngineProject";

export function App({ engineUrl }: { engineUrl: string }) {
  const { client, status, project, error } = useEngineProject(engineUrl);
  const [commandError, setCommandError] = useState<string | null>(null);
  const connected = status === "open";
  const canEdit = connected && project !== null;

  // UI state is not changed here: the new track arrives through project.changed like any other change.
  const addTrack = (kind: TrackKind): void => {
    setCommandError(null);
    client.call("track.create", { kind }).catch((reason: unknown) => {
      setCommandError(`Could not add track: ${reason instanceof Error ? reason.message : String(reason)}`);
    });
  };

  const message = commandError ?? error;

  return (
    <div className="app">
      <header className="topbar">
        <div className="brand">
          <span className="brand-mark" aria-hidden="true" />
          Vibe DAW
        </div>
        <Transport project={project} />
        <div className="topbar-spacer" />
        <ConnectionIndicator status={status} url={engineUrl} />
      </header>

      <main className="arrangement" aria-label="Arrangement">
        <div className="ruler-row">
          <div className="ruler" aria-hidden="true">
            {Array.from({ length: 16 }, (_, bar) => (
              <span key={bar} className="ruler-bar">
                {bar + 1}
              </span>
            ))}
          </div>
          <div className="ruler-corner">{project === null ? "No project" : (project.name ?? "Untitled")}</div>
        </div>

        <TrackList tracks={project?.tracks ?? []} loaded={project !== null} />

        <div className="drop-row">
          <div className="lane-filler" />
          <div className="add-buttons" role="group" aria-label="Add track">
            <button type="button" onClick={() => addTrack("midi")} disabled={!canEdit}>
              Add MIDI track
            </button>
            <button type="button" onClick={() => addTrack("audio")} disabled={!canEdit}>
              Add audio track
            </button>
          </div>
        </div>
      </main>

      <footer className="statusbar">
        {message !== null ? (
          <span role="alert" className="statusbar-error">
            {message}
          </span>
        ) : (
          <span>
            {project === null ? "No project open" : `${project.tracks.length} tracks`} ·{" "}
            <span className="statusbar-engine-url">{engineUrl}</span>
          </span>
        )}
      </footer>
    </div>
  );
}
