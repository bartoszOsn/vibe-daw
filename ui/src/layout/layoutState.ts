// Sizes and collapsed state of the resizable panels (browser sidebar, detail panel). This is view-only
// UI state, not project state, so it does not go through the engine; it is kept in localStorage.
import { useCallback, useEffect, useState } from "react";

/** What the bottom panel shows (T-056): the detail view (clip / devices), the mixer or the versions (T-082). */
export type BottomView = "detail" | "mixer" | "versions";

export interface LayoutState {
  /** Width of the browser sidebar in CSS px (when expanded). */
  browserWidth: number;
  browserCollapsed: boolean;
  /** Height of the detail panel in CSS px (when expanded). */
  detailHeight: number;
  detailCollapsed: boolean;
  /** Tab shown in the bottom panel (T-056). */
  bottomView: BottomView;
}

export const LAYOUT_STORAGE_KEY = "vibe-daw.layout.v1";

/** Limits in CSS px. The upper limits are further reduced to what fits in the window (see App). */
export const layoutLimits = {
  browserWidth: { min: 160, max: 480, initial: 220 },
  detailHeight: { min: 120, max: 1200, initial: 260 },
  /** Space always left for the arrangement next to / above the panels. */
  arrangementMinWidth: 400,
  arrangementMinHeight: 160,
  /** Thickness of a splitter bar. */
  splitter: 5,
} as const;

/** The fixed layout sizes as CSS custom properties, set on the app root so CSS and TS share one value. */
export const layoutCssVariables = {
  "--size-splitter": `${layoutLimits.splitter}px`,
  "--arrangement-min-width": `${layoutLimits.arrangementMinWidth}px`,
  "--arrangement-min-height": `${layoutLimits.arrangementMinHeight}px`,
};

export const defaultLayout: LayoutState = {
  browserWidth: layoutLimits.browserWidth.initial,
  browserCollapsed: false,
  detailHeight: layoutLimits.detailHeight.initial,
  detailCollapsed: false,
  bottomView: "detail",
};

export function clamp(value: number, min: number, max: number): number {
  return Math.min(Math.max(value, min), Math.max(min, max));
}

function sizeOr(value: unknown, limits: { min: number; max: number }, fallback: number): number {
  return typeof value === "number" && Number.isFinite(value)
    ? Math.round(clamp(value, limits.min, limits.max))
    : fallback;
}

/** Parses stored JSON; anything missing or invalid falls back to the default value of that field. */
export function parseLayout(json: string | null): LayoutState {
  if (json === null) return defaultLayout;
  let raw: unknown;
  try {
    raw = JSON.parse(json);
  } catch {
    return defaultLayout;
  }
  if (typeof raw !== "object" || raw === null) return defaultLayout;
  const stored = raw as Partial<Record<keyof LayoutState, unknown>>;
  return {
    browserWidth: sizeOr(stored.browserWidth, layoutLimits.browserWidth, defaultLayout.browserWidth),
    browserCollapsed:
      typeof stored.browserCollapsed === "boolean" ? stored.browserCollapsed : defaultLayout.browserCollapsed,
    detailHeight: sizeOr(stored.detailHeight, layoutLimits.detailHeight, defaultLayout.detailHeight),
    detailCollapsed:
      typeof stored.detailCollapsed === "boolean" ? stored.detailCollapsed : defaultLayout.detailCollapsed,
    bottomView:
      stored.bottomView === "detail" || stored.bottomView === "mixer" || stored.bottomView === "versions"
        ? stored.bottomView
        : defaultLayout.bottomView,
  };
}

function readStored(): string | null {
  try {
    return window.localStorage.getItem(LAYOUT_STORAGE_KEY);
  } catch {
    return null; // Storage disabled (e.g. privacy settings): use the defaults.
  }
}

function writeStored(layout: LayoutState): void {
  try {
    window.localStorage.setItem(LAYOUT_STORAGE_KEY, JSON.stringify(layout));
  } catch {
    // Storage full or disabled: the layout just is not remembered.
  }
}

/** A layout change, or a function computing it from the current layout. */
export type LayoutChange = Partial<LayoutState> | ((current: LayoutState) => Partial<LayoutState>);

/** Layout state loaded from and saved to localStorage; the update function is stable. */
export function useLayoutState(): [LayoutState, (change: LayoutChange) => void] {
  const [layout, setLayout] = useState<LayoutState>(() => parseLayout(readStored()));
  useEffect(() => writeStored(layout), [layout]);
  const update = useCallback(
    (change: LayoutChange): void =>
      setLayout((current) => ({ ...current, ...(typeof change === "function" ? change(current) : change) })),
    [],
  );
  return [layout, update];
}
