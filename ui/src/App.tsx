import type { TrackKind } from "@vibe-daw/schema";
import { type CSSProperties, useRef, useState } from "react";
import { BROWSER_PANEL_ID, BrowserPanel } from "./components/BrowserPanel";
import { ConnectionIndicator } from "./components/ConnectionIndicator";
import { DETAIL_PANEL_ID, DetailPanel } from "./components/DetailPanel";
import { TrackList } from "./components/TrackList";
import { Transport } from "./components/Transport";
import { useEngineProject } from "./engine/useEngineProject";
import { Splitter } from "./layout/Splitter";
import { clamp, layoutCssVariables, layoutLimits, useLayoutState } from "./layout/layoutState";
import { useElementSize } from "./layout/useElementSize";

const { browserWidth: browserLimits, detailHeight: detailLimits } = layoutLimits;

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

  // Panel sizes are limited to what fits next to a minimum-size arrangement. The stored sizes are kept, so
  // a panel gets its size back when the window grows again.
  const [layout, updateLayout] = useLayoutState();
  const workspaceRef = useRef<HTMLDivElement>(null);
  const centerRef = useRef<HTMLDivElement>(null);
  const workspace = useElementSize(workspaceRef);
  const center = useElementSize(centerRef);
  const browserMax =
    workspace.width > 0
      ? Math.min(
          browserLimits.max,
          workspace.width - layoutLimits.arrangementMinWidth - layoutLimits.splitter,
        )
      : browserLimits.max;
  const detailMax =
    center.height > 0
      ? Math.min(detailLimits.max, center.height - layoutLimits.arrangementMinHeight - layoutLimits.splitter)
      : detailLimits.max;
  const browserWidth = Math.round(clamp(layout.browserWidth, browserLimits.min, browserMax));
  const detailHeight = Math.round(clamp(layout.detailHeight, detailLimits.min, detailMax));

  return (
    <div className="app" style={layoutCssVariables as CSSProperties}>
      <header className="topbar" aria-label="Transport bar" data-testid="transport-bar">
        <div className="brand">
          <span className="brand-mark" aria-hidden="true" />
          Vibe DAW
        </div>
        <Transport project={project} />
        <div className="topbar-spacer" />
        <ConnectionIndicator status={status} url={engineUrl} />
      </header>

      <div className="workspace" ref={workspaceRef}>
        <BrowserPanel
          collapsed={layout.browserCollapsed}
          width={browserWidth}
          onToggle={() => updateLayout({ browserCollapsed: !layout.browserCollapsed })}
        />
        {layout.browserCollapsed ? null : (
          <Splitter
            orientation="vertical"
            label="Resize browser"
            controls={BROWSER_PANEL_ID}
            testId="splitter-browser"
            value={browserWidth}
            min={browserLimits.min}
            max={browserMax}
            direction={1}
            onChange={(value) => updateLayout({ browserWidth: value })}
            onCollapse={() => updateLayout({ browserCollapsed: true })}
          />
        )}
        <div className="center" ref={centerRef}>
          <main className="arrangement" aria-label="Arrangement" data-testid="arrangement-view">
            <div className="ruler-row">
              <div className="ruler" aria-hidden="true">
                {Array.from({ length: 16 }, (_, bar) => (
                  <span key={bar} className="ruler-bar">
                    {bar + 1}
                  </span>
                ))}
              </div>
              <div className="ruler-corner">
                {project === null ? "No project" : (project.name ?? "Untitled")}
              </div>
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
          {layout.detailCollapsed ? null : (
            <Splitter
              orientation="horizontal"
              label="Resize detail view"
              controls={DETAIL_PANEL_ID}
              testId="splitter-detail"
              value={detailHeight}
              min={detailLimits.min}
              max={detailMax}
              direction={-1}
              onChange={(value) => updateLayout({ detailHeight: value })}
              onCollapse={() => updateLayout({ detailCollapsed: true })}
            />
          )}
          <DetailPanel
            collapsed={layout.detailCollapsed}
            height={detailHeight}
            onToggle={() => updateLayout({ detailCollapsed: !layout.detailCollapsed })}
          />
        </div>
      </div>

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
