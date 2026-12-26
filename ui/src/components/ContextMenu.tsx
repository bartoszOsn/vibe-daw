// The app's menus (T-029, T-157; WAI-ARIA menu pattern): separators, submenus, check marks, shortcuts and color rows.
// The items are plain data (menuModel.ts). While a menu is open it has the whole keyboard: arrow keys, Home and End
// move, Right and Left open and close a submenu, Enter or Space chooses, Escape closes one level, Tab closes the menu,
// and no other key reaches the app (no playback, no delete). A click outside or a scroll closes the menu.
//
// For a right-click menu use useContextMenu(); selectionForMenu() has the rule which items it acts on.
import { useEffect, useId, useLayoutEffect, useRef, useState } from "react";
import { createPortal } from "react-dom";
import {
  type ContextMenuItem,
  firstPosition,
  isColorRow,
  isEnabled,
  isSubmenu,
  type MenuPosition,
  openLevels,
  positionAt,
  pressKey,
} from "./menuModel";

export type { ContextMenuItem } from "./menuModel";

/**
 * Why a menu closed: an item was chosen ("select", its onSelect runs next), a click elsewhere ("leave", what was clicked
 * gets the focus), or anything else ("cancel": Escape, Tab, a scroll, another window; the focus goes back).
 */
export type MenuCloseReason = "cancel" | "select" | "leave";

/** How long the mouse rests on an item before a submenu opens or closes, so that it can cut the corner to one. */
const SUBMENU_DELAY_MS = 200;
/** Submenus overlap their parent by this much. */
const SUBMENU_OVERLAP_PX = 3;

type Place = { x: number; y: number } | { besideId: string };

function samePath(a: readonly number[], b: readonly number[]): boolean {
  return a.length === b.length && a.every((value, index) => value === b[index]);
}

/** One open level: the menu itself or a submenu. */
function MenuLevel({
  id,
  label,
  items,
  parents,
  position,
  place,
}: {
  id: string;
  label: string;
  items: readonly ContextMenuItem[];
  /** The path of the item that opened this level. */
  parents: readonly number[];
  position: MenuPosition;
  place: Place;
}) {
  const ref = useRef<HTMLDivElement>(null);
  const x = "x" in place ? place.x : null;
  const y = "y" in place ? place.y : null;
  const besideId = "besideId" in place ? place.besideId : null;
  const [corner, setCorner] = useState({ left: x ?? 0, top: y ?? 0 });

  // Inside the window once the size is known; a submenu without room on the right goes to the left.
  useLayoutEffect(() => {
    if (ref.current === null) return;
    const { width, height } = ref.current.getBoundingClientRect();
    const beside = besideId === null ? undefined : document.getElementById(besideId)?.getBoundingClientRect();
    let left = x ?? 0;
    if (beside !== undefined) {
      left = beside.right - SUBMENU_OVERLAP_PX;
      if (left + width > window.innerWidth) left = beside.left - width + SUBMENU_OVERLAP_PX;
    }
    const top = beside?.top ?? y ?? 0;
    setCorner({
      left: Math.max(0, Math.min(left, window.innerWidth - width)),
      top: Math.max(0, Math.min(top, window.innerHeight - height)),
    });
  }, [x, y, besideId]);

  const depth = parents.length;
  const activeIndex = position.path[depth] ?? -1;
  const hasChecks = items.some((item) => typeof item === "object" && "checked" in item);
  return (
    <div
      ref={ref}
      id={id}
      className="context-menu"
      role="menu"
      aria-label={label}
      tabIndex={-1}
      data-has-checks={hasChecks}
      style={corner}
    >
      {items.map((item, index) => {
        const path = [...parents, index].join("-");
        const itemId = `${id}-${String(index)}`;
        if (item === "separator")
          return <div key={index} role="separator" className="context-menu-separator" />;
        const active = index === activeIndex;
        if (isColorRow(item)) {
          return (
            <div
              key={index}
              role="group"
              aria-label={item.label}
              className="context-menu-colors"
              data-menu-path={path}
            >
              {item.colors.map(({ name, value }, color) => (
                <button
                  key={value}
                  id={`${itemId}-${String(color)}`}
                  type="button"
                  role="menuitemradio"
                  aria-checked={value === item.selected}
                  aria-label={name}
                  title={name}
                  className="context-menu-color"
                  style={{ backgroundColor: value }}
                  data-active={active && color === position.color}
                  data-menu-color={color}
                  tabIndex={-1}
                  disabled={!isEnabled(item)}
                />
              ))}
            </div>
          );
        }
        const submenu = isSubmenu(item);
        const open = submenu && active && position.path.length > depth + 1;
        const checked = submenu ? undefined : item.checked;
        return (
          <button
            key={index}
            id={itemId}
            type="button"
            role={checked === undefined ? "menuitem" : "menuitemcheckbox"}
            aria-checked={checked}
            aria-haspopup={submenu ? "menu" : undefined}
            aria-expanded={submenu ? open : undefined}
            className={
              !submenu && item.isNote === true ? "context-menu-item context-menu-note" : "context-menu-item"
            }
            data-active={active}
            data-menu-path={path}
            tabIndex={-1}
            disabled={!isEnabled(item)}
          >
            <span>{item.label}</span>
            {submenu ? (
              <span className="context-menu-arrow" aria-hidden="true" />
            ) : item.shortcut === undefined ? null : (
              <kbd className="context-menu-shortcut">{item.shortcut}</kbd>
            )}
          </button>
        );
      })}
    </div>
  );
}

export function ContextMenu({
  x,
  y,
  label,
  items,
  keepFocus = false,
  onClose,
}: {
  /** Viewport position (client px) of the top-left corner. */
  x: number;
  y: number;
  label: string;
  items: readonly ContextMenuItem[];
  /** The focus stays where it is, e.g. in the text field that the menu belongs to. The keys go to the menu anyway. */
  keepFocus?: boolean;
  onClose: (reason: MenuCloseReason) => void;
}) {
  const rootRef = useRef<HTMLDivElement>(null);
  const id = useId();
  const [position, setPosition] = useState<MenuPosition>(() => firstPosition(items));
  const hoverTimer = useRef<ReturnType<typeof setTimeout> | undefined>(undefined);

  const levels = openLevels(items, position.path);
  const levelId = (depth: number): string => [id, ...position.path.slice(0, depth)].join("-");
  const deepest = levels.length - 1;
  const activeIndex = position.path[deepest] ?? -1;
  const activeItem = levels[deepest]?.[activeIndex];
  const activeId =
    activeItem === undefined
      ? levelId(deepest)
      : `${levelId(deepest)}-${String(activeIndex)}${isColorRow(activeItem) ? `-${String(position.color)}` : ""}`;

  const go = (next: MenuPosition): void => {
    clearTimeout(hoverTimer.current);
    setPosition(next);
  };
  const choose = (at: MenuPosition): void => {
    const item = openLevels(items, at.path)[at.path.length - 1]?.[at.path.at(-1) ?? -1];
    if (item === undefined || item === "separator" || isSubmenu(item) || !isEnabled(item)) return;
    onClose("select");
    if (!isColorRow(item)) item.onSelect();
    else {
      const color = item.colors[at.color];
      if (color !== undefined) item.onSelect(color.value);
    }
  };
  const onKeyDown = (event: KeyboardEvent): void => {
    // On window and first, so also keys that a text field or a shortcut would take stay here.
    event.preventDefault();
    event.stopImmediatePropagation();
    if (event.ctrlKey || event.metaKey || event.altKey) return;
    const result = pressKey(items, { ...position, path: position.path.slice(0, levels.length) }, event.key);
    if (result === null) return;
    if (result === "choose") {
      if (!event.repeat) choose(position);
    } else if (typeof result === "string") onClose(result);
    else go(result);
  };

  const latest = useRef({ onKeyDown, onClose });
  useLayoutEffect(() => {
    latest.current = { onKeyDown, onClose };
  });
  useEffect(() => {
    const isInside = (target: EventTarget | null): boolean =>
      target instanceof Node && rootRef.current?.contains(target) === true;
    const onKey = (event: KeyboardEvent): void => latest.current.onKeyDown(event);
    const onPointerDown = (event: PointerEvent): void => {
      if (!isInside(event.target)) latest.current.onClose("leave");
    };
    const onScroll = (event: Event): void => {
      if (!isInside(event.target)) latest.current.onClose("cancel");
    };
    const onBlur = (): void => latest.current.onClose("cancel");
    window.addEventListener("keydown", onKey, true);
    window.addEventListener("pointerdown", onPointerDown, true);
    window.addEventListener("scroll", onScroll, true);
    window.addEventListener("blur", onBlur);
    return () => {
      window.removeEventListener("keydown", onKey, true);
      window.removeEventListener("pointerdown", onPointerDown, true);
      window.removeEventListener("scroll", onScroll, true);
      window.removeEventListener("blur", onBlur);
      clearTimeout(hoverTimer.current);
    };
  }, []);

  // With no item to choose (e.g. all disabled while disconnected) the menu itself takes the focus.
  useLayoutEffect(() => {
    const element = document.getElementById(activeId);
    if (!keepFocus) {
      element?.focus();
      return;
    }
    element?.scrollIntoView({ block: "nearest" });
    // The focus stays in the field: tell a screen reader which item is active.
    const field = document.activeElement;
    field?.setAttribute("aria-activedescendant", activeId);
    return () => field?.removeAttribute("aria-activedescendant");
  }, [activeId, keepFocus]);

  /** The item (and swatch) an event is on. */
  const positionOf = (target: EventTarget): MenuPosition | null => {
    if (!(target instanceof Element)) return null;
    const path = target.closest<HTMLElement>("[data-menu-path]")?.dataset["menuPath"]?.split("-").map(Number);
    if (path === undefined) return null;
    const color = target.closest<HTMLElement>("[data-menu-color]")?.dataset["menuColor"];
    const at = positionAt(items, path.slice(0, -1), path.at(-1) ?? -1);
    return color === undefined ? at : { ...at, color: Number(color) };
  };
  const itemAt = (path: readonly number[]): ContextMenuItem | undefined =>
    openLevels(items, path)[path.length - 1]?.[path.at(-1) ?? -1];

  const onPointerMove = (target: EventTarget): void => {
    const at = positionOf(target);
    if (at === null || !isEnabled(itemAt(at.path))) return;
    clearTimeout(hoverTimer.current);
    // On the way to the submenu that this item opened.
    if (position.path.length > at.path.length && samePath(position.path.slice(0, at.path.length), at.path))
      return;
    const isDeepest = at.path.length === position.path.length;
    if (isDeepest && !(samePath(at.path, position.path) && at.color === position.color)) setPosition(at);
    const opens = isSubmenu(itemAt(at.path));
    if (isDeepest && !opens) return;
    hoverTimer.current = setTimeout(
      () => setPosition(opens ? { path: [...at.path, -1], color: 0 } : at),
      SUBMENU_DELAY_MS,
    );
  };
  const onClick = (target: EventTarget): void => {
    const at = positionOf(target);
    if (at === null) return;
    if (isSubmenu(itemAt(at.path))) go({ path: [...at.path, -1], color: 0 });
    // Between two swatches nothing is chosen.
    else if (!isColorRow(itemAt(at.path)) || (target as Element).closest("[data-menu-color]") !== null)
      choose(at);
  };

  // In the body: no scrolling or clipping parent cuts the menu off, and React's events stop here, so that a menu inside
  // e.g. a track header does not start a drag there.
  return createPortal(
    <div
      ref={rootRef}
      onPointerDown={(event) => event.stopPropagation()}
      onMouseDown={(event) => {
        event.stopPropagation();
        event.preventDefault(); // the focus stays on the active item, or in the text field
      }}
      onDoubleClick={(event) => event.stopPropagation()}
      onContextMenu={(event) => event.stopPropagation()}
      onPointerMove={(event) => {
        event.stopPropagation();
        onPointerMove(event.target);
      }}
      onClick={(event) => {
        event.stopPropagation();
        onClick(event.target);
      }}
    >
      {levels.map((level, depth) => {
        const parents = position.path.slice(0, depth);
        const opener = depth === 0 ? undefined : levels[depth - 1]?.[parents.at(-1) ?? -1];
        return (
          <MenuLevel
            key={parents.join("-")}
            id={levelId(depth)}
            label={typeof opener === "object" ? opener.label : label}
            items={level}
            parents={parents}
            position={position}
            place={depth === 0 ? { x, y } : { besideId: levelId(depth) }}
          />
        );
      })}
    </div>,
    document.body,
  );
}
