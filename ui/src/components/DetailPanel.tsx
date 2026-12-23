// Bottom panel (Ableton's detail view): hosts the piano roll of the open clip (T-030) or a device chain
// (T-056), the mixer (T-056, like the mixer in Live 12's Arrangement View) and the versions (T-082). Tabs in
// the header switch between "Detail", "Mixer" and "Versions" (Ctrl+Alt+M toggles the mixer, see App); which
// one is shown is view state.
// Shows a hint while nothing is open in the detail tab.
import type { CSSProperties, KeyboardEvent as ReactKeyboardEvent, ReactNode } from "react";
import type { BottomView } from "../layout/layoutState";
import { PanelToggle } from "./PanelToggle";

export const DETAIL_PANEL_ID = "detail-panel";
const BODY_ID = "detail-panel-body";

const TABS: readonly { view: BottomView; label: string }[] = [
  { view: "detail", label: "Detail" },
  { view: "mixer", label: "Mixer" },
  { view: "versions", label: "Versions" },
];

const TAB_TITLES: Record<BottomView, string> = {
  detail: "Clip and devices",
  mixer: "Mixer (Ctrl+Alt+M)",
  versions: "Saved versions, A/B comparison and differences",
};

export function DetailPanel({
  collapsed,
  height,
  view,
  onToggle,
  onViewChange,
  mixer,
  versions,
  children,
}: {
  collapsed: boolean;
  /** Height in CSS px when expanded. */
  height: number;
  /** The tab shown. */
  view: BottomView;
  onToggle: () => void;
  /** Shows `view` (and expands the panel). */
  onViewChange: (view: BottomView) => void;
  /** Content of the mixer tab. */
  mixer: ReactNode;
  /** Content of the versions tab. */
  versions: ReactNode;
  /** View of the open clip or device chain; the hint is shown without one. */
  children?: ReactNode;
}) {
  const onTabKeyDown = (event: ReactKeyboardEvent<HTMLButtonElement>): void => {
    // WAI-ARIA tabs: arrows move between the tabs and select them.
    if (
      event.key !== "ArrowLeft" &&
      event.key !== "ArrowRight" &&
      event.key !== "Home" &&
      event.key !== "End"
    )
      return;
    event.preventDefault();
    const index = TABS.findIndex((tab) => tab.view === view);
    const next =
      event.key === "Home"
        ? 0
        : event.key === "End"
          ? TABS.length - 1
          : (index + (event.key === "ArrowRight" ? 1 : TABS.length - 1)) % TABS.length;
    const tab = TABS[next];
    if (tab === undefined) return;
    onViewChange(tab.view);
    const tablist = event.currentTarget.parentElement;
    (tablist?.querySelectorAll<HTMLElement>('[role="tab"]')[next] ?? null)?.focus();
  };
  const hasContent = children !== undefined && children !== null;
  return (
    <section
      id={DETAIL_PANEL_ID}
      className="panel detail"
      aria-label="Detail view"
      data-testid="detail-panel"
      data-collapsed={collapsed}
      data-view={view}
      style={collapsed ? undefined : ({ "--detail-height": `${height}px` } as CSSProperties)}
    >
      <div className="panel-header">
        <div className="panel-tabs" role="tablist" aria-label="Bottom panel">
          {TABS.map((tab) => (
            <button
              key={tab.view}
              type="button"
              role="tab"
              className="panel-tab"
              aria-selected={view === tab.view}
              aria-controls={collapsed ? undefined : BODY_ID}
              tabIndex={view === tab.view ? 0 : -1}
              aria-keyshortcuts={tab.view === "mixer" ? "Control+Alt+M" : undefined}
              title={TAB_TITLES[tab.view]}
              data-testid={`bottom-tab-${tab.view}`}
              onClick={() => onViewChange(tab.view)}
              onKeyDown={onTabKeyDown}
            >
              {tab.label}
            </button>
          ))}
        </div>
        <PanelToggle
          label={collapsed ? "Show detail view" : "Hide detail view"}
          controls={DETAIL_PANEL_ID}
          expanded={!collapsed}
          arrow={collapsed ? "up" : "down"}
          onClick={onToggle}
        />
      </div>
      {collapsed ? null : view === "mixer" ? (
        <div id={BODY_ID} role="tabpanel" aria-label="Mixer" className="panel-body detail-body-mixer">
          {mixer}
        </div>
      ) : view === "versions" ? (
        <div id={BODY_ID} role="tabpanel" aria-label="Versions" className="panel-body detail-body-versions">
          {versions}
        </div>
      ) : hasContent ? (
        <div
          id={BODY_ID}
          role="tabpanel"
          aria-label="Detail"
          className="panel-body detail-body detail-body-content"
        >
          {children}
        </div>
      ) : (
        <div id={BODY_ID} role="tabpanel" aria-label="Detail" className="panel-body detail-body">
          <p className="panel-hint">Double-click a MIDI clip to see its notes.</p>
        </div>
      )}
    </section>
  );
}
