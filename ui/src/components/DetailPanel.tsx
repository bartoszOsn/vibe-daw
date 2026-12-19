// Bottom panel (Ableton's detail view): will host the piano roll (clip view) and the device chain.
// Placeholder until those views exist.
import type { CSSProperties } from "react";
import { PanelToggle } from "./PanelToggle";

export const DETAIL_PANEL_ID = "detail-panel";

export function DetailPanel({
  collapsed,
  height,
  onToggle,
}: {
  collapsed: boolean;
  /** Height in CSS px when expanded. */
  height: number;
  onToggle: () => void;
}) {
  return (
    <section
      id={DETAIL_PANEL_ID}
      className="panel detail"
      aria-label="Detail view"
      data-testid="detail-panel"
      data-collapsed={collapsed}
      style={collapsed ? undefined : ({ "--detail-height": `${height}px` } as CSSProperties)}
    >
      <div className="panel-header">
        <h2 className="panel-title">Detail view</h2>
        <PanelToggle
          label={collapsed ? "Show detail view" : "Hide detail view"}
          controls={DETAIL_PANEL_ID}
          expanded={!collapsed}
          arrow={collapsed ? "up" : "down"}
          onClick={onToggle}
        />
      </div>
      {collapsed ? null : (
        <div className="panel-body detail-body">
          <p className="panel-hint">Select a clip to edit its notes, or a track to see its devices.</p>
        </div>
      )}
    </section>
  );
}
