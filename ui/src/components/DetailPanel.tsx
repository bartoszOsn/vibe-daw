// Bottom panel (Ableton's detail view): hosts the piano roll of the open clip (T-030) and, later, the
// device chain. Shows a hint while nothing is open.
import type { CSSProperties, ReactNode } from "react";
import { PanelToggle } from "./PanelToggle";

export const DETAIL_PANEL_ID = "detail-panel";

export function DetailPanel({
  collapsed,
  height,
  onToggle,
  children,
}: {
  collapsed: boolean;
  /** Height in CSS px when expanded. */
  height: number;
  onToggle: () => void;
  /** View of the open clip; the hint is shown without one. */
  children?: ReactNode;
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
      {collapsed ? null : children !== undefined && children !== null ? (
        <div className="panel-body detail-body detail-body-content">{children}</div>
      ) : (
        <div className="panel-body detail-body">
          <p className="panel-hint">Double-click a MIDI clip to see its notes.</p>
        </div>
      )}
    </section>
  );
}
