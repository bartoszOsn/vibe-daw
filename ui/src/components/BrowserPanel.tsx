// Left sidebar (Ableton's browser). Placeholder until the plugin/device browser is implemented: it shows
// the categories it will contain, without items.
import type { CSSProperties } from "react";
import { PanelToggle } from "./PanelToggle";

export const BROWSER_PANEL_ID = "browser-panel";

const categories = ["Instruments", "Audio Effects", "MIDI Effects", "Plug-ins", "Samples"];

export function BrowserPanel({
  collapsed,
  width,
  onToggle,
}: {
  collapsed: boolean;
  /** Width in CSS px when expanded. */
  width: number;
  onToggle: () => void;
}) {
  return (
    <aside
      id={BROWSER_PANEL_ID}
      className="panel browser"
      aria-label="Browser"
      data-testid="browser-panel"
      data-collapsed={collapsed}
      style={collapsed ? undefined : ({ "--browser-width": `${width}px` } as CSSProperties)}
    >
      <div className="panel-header">
        {collapsed ? null : <h2 className="panel-title">Browser</h2>}
        <PanelToggle
          label={collapsed ? "Show browser" : "Hide browser"}
          controls={BROWSER_PANEL_ID}
          expanded={!collapsed}
          arrow={collapsed ? "right" : "left"}
          onClick={onToggle}
        />
      </div>
      {collapsed ? null : (
        <div className="panel-body browser-body">
          <h3 className="browser-heading">Categories</h3>
          <ul className="browser-categories" aria-label="Browser categories">
            {categories.map((category) => (
              <li key={category} className="browser-category">
                {category}
              </li>
            ))}
          </ul>
          <p className="panel-hint">Devices and plug-ins will be listed here.</p>
        </div>
      )}
    </aside>
  );
}
