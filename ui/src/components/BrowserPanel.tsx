// Left sidebar (Ableton's browser, T-052): the plugin catalogue (plugins.list) in the categories
// Instruments, Audio Effects (built-in devices) and Plugins (scanned VST3), a search field and "Rescan
// plugins" (plugins.scan). Double-click or Enter adds the item to the selected track; items can also be
// dragged onto a track (header or lane) or the open device chain (useDeviceDrop). Up/Down move between
// the shown items, Home/End jump to the first/last one; one item is in the tab order (roving tabindex).
import type { PluginInfo } from "@vibe-daw/schema";
import { type CSSProperties, type KeyboardEvent, useMemo, useRef, useState } from "react";
import {
  type BrowserCategoryId,
  browserSections,
  PLUGIN_DRAG_TYPE,
  pluginCategoryDragType,
} from "../browser/pluginCatalog";
import type { AddDevice } from "../browser/useDeviceAdding";
import type { PluginCatalog } from "../browser/usePluginCatalog";
import { PanelToggle } from "./PanelToggle";

export const BROWSER_PANEL_ID = "browser-panel";

const ITEM_HINT = "Double-click or Enter: add to the selected track. Drag onto a track or a device chain.";

function itemDomId(pluginId: string): string {
  return `browser-item-${pluginId.replace(/[^A-Za-z0-9_-]/g, "_")}`;
}

export function BrowserPanel({
  collapsed,
  width,
  onToggle,
  catalog,
  connected,
  canEdit,
  selectedTrackId,
  addDevice,
  onError,
}: {
  collapsed: boolean;
  /** Width in CSS px when expanded. */
  width: number;
  onToggle: () => void;
  catalog: PluginCatalog;
  /** Rescanning needs the engine but no open project. */
  connected: boolean;
  canEdit: boolean;
  /** Track that double-click / Enter adds to. */
  selectedTrackId: string | null;
  addDevice: AddDevice;
  onError: (message: string) => void;
}) {
  const [query, setQuery] = useState("");
  const [collapsedSections, setCollapsedSections] = useState<ReadonlySet<BrowserCategoryId>>(new Set());
  const [activeId, setActiveId] = useState<string | null>(null);
  const listRef = useRef<HTMLDivElement>(null);

  const searching = query.trim() !== "";
  const sections = useMemo(() => browserSections(catalog.plugins, query), [catalog.plugins, query]);
  const shownSections = sections.filter((section) => !searching || section.items.length > 0);
  const isOpen = (id: BrowserCategoryId): boolean => searching || !collapsedSections.has(id);
  const shownItems = shownSections.flatMap((section) => (isOpen(section.id) ? section.items : []));
  // The roving tab stop: the active item if it is shown, else the first shown item.
  const tabStopId = shownItems.some((item) => item.id === activeId) ? activeId : (shownItems[0]?.id ?? null);

  const toggleSection = (id: BrowserCategoryId): void =>
    setCollapsedSections((current) => {
      const next = new Set(current);
      if (next.has(id)) next.delete(id);
      else next.add(id);
      return next;
    });

  const addToSelectedTrack = (plugin: PluginInfo): void => {
    if (!canEdit) return;
    if (selectedTrackId === null) {
      onError(`Select a track to add ${plugin.name} to`);
      return;
    }
    addDevice(plugin.id, selectedTrackId);
  };

  const focusItem = (pluginId: string): void => {
    setActiveId(pluginId);
    listRef.current?.querySelector<HTMLElement>(`#${itemDomId(pluginId)}`)?.focus();
  };

  const onItemKeyDown = (event: KeyboardEvent<HTMLLIElement>, plugin: PluginInfo): void => {
    if (event.ctrlKey || event.metaKey || event.altKey) return;
    const position = shownItems.findIndex((item) => item.id === plugin.id);
    let next: PluginInfo | undefined;
    if (event.key === "ArrowDown") next = shownItems[position + 1];
    else if (event.key === "ArrowUp") next = shownItems[position - 1];
    else if (event.key === "Home") next = shownItems[0];
    else if (event.key === "End") next = shownItems[shownItems.length - 1];
    else if (event.key === "Enter") {
      event.preventDefault();
      if (!event.repeat) addToSelectedTrack(plugin);
      return;
    } else return;
    event.preventDefault();
    if (next !== undefined) focusItem(next.id);
  };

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
        <>
          <div className="browser-search">
            <input
              type="search"
              className="browser-search-input"
              aria-label="Search devices and plugins"
              placeholder="Search"
              spellCheck={false}
              value={query}
              onChange={(event) => setQuery(event.target.value)}
              onKeyDown={(event) => {
                if (event.key === "Escape" && query !== "") {
                  event.preventDefault();
                  setQuery("");
                } else if (event.key === "ArrowDown" && shownItems[0] !== undefined) {
                  event.preventDefault();
                  focusItem(shownItems[0].id);
                }
              }}
            />
          </div>
          <div className="panel-body browser-body" ref={listRef}>
            {shownSections.length === 0 ? (
              <p className="panel-hint">No devices or plugins match “{query.trim()}”.</p>
            ) : (
              shownSections.map((section) => {
                const open = isOpen(section.id);
                const listId = `browser-section-${section.id}`;
                return (
                  <section key={section.id} className="browser-section" aria-label={section.label}>
                    <h3 className="browser-heading">
                      <button
                        type="button"
                        className="browser-heading-toggle"
                        aria-expanded={open}
                        aria-controls={listId}
                        disabled={searching}
                        onClick={() => toggleSection(section.id)}
                      >
                        <svg viewBox="0 0 16 16" width="8" height="8" aria-hidden="true">
                          <path d={open ? "m3 6 5 5 5-5z" : "m6 3 5 5-5 5z"} />
                        </svg>
                        {section.label}
                        <span className="browser-count">{section.items.length}</span>
                      </button>
                    </h3>
                    {!open ? null : section.items.length === 0 ? (
                      <p className="browser-empty" id={listId}>
                        {section.id === "plugins"
                          ? "No plugins found. Use Rescan plugins."
                          : "None available."}
                      </p>
                    ) : (
                      <ul className="browser-items" id={listId} role="listbox" aria-label={section.label}>
                        {section.items.map((plugin) => (
                          <li
                            key={plugin.id}
                            id={itemDomId(plugin.id)}
                            className="browser-item"
                            role="option"
                            aria-selected={plugin.id === activeId}
                            aria-keyshortcuts="Enter"
                            data-plugin-id={plugin.id}
                            data-category={plugin.category}
                            tabIndex={plugin.id === tabStopId ? 0 : -1}
                            draggable={canEdit}
                            title={`${plugin.name}${plugin.vendor === "" ? "" : ` (${plugin.vendor})`}\n${ITEM_HINT}`}
                            onFocus={() => setActiveId(plugin.id)}
                            onClick={() => setActiveId(plugin.id)}
                            onDoubleClick={() => addToSelectedTrack(plugin)}
                            onKeyDown={(event) => onItemKeyDown(event, plugin)}
                            onDragStart={(event) => {
                              setActiveId(plugin.id);
                              event.dataTransfer.effectAllowed = "copy";
                              event.dataTransfer.setData(PLUGIN_DRAG_TYPE, plugin.id);
                              event.dataTransfer.setData(pluginCategoryDragType(plugin.category), plugin.id);
                              event.dataTransfer.setData("text/plain", plugin.name);
                            }}
                          >
                            <span
                              className={`browser-item-icon browser-item-${plugin.category}`}
                              aria-hidden="true"
                            />
                            <span className="browser-item-name">{plugin.name}</span>
                            {plugin.builtIn ? null : (
                              <span className="browser-item-vendor">{plugin.vendor}</span>
                            )}
                          </li>
                        ))}
                      </ul>
                    )}
                  </section>
                );
              })
            )}
          </div>
          <div className="browser-footer">
            <button
              type="button"
              className="browser-rescan"
              disabled={catalog.scanning || !connected}
              onClick={catalog.rescan}
              title="Scan the VST3 folders for new plugins"
            >
              {catalog.scanning ? "Scanning…" : "Rescan plugins"}
            </button>
            <span className="browser-status" role="status">
              {catalog.scanMessage ?? ""}
            </span>
          </div>
        </>
      )}
    </aside>
  );
}
