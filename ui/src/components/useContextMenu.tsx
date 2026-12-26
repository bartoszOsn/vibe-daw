// A right-click menu for one kind of target (T-157), e.g. a clip:
//
//   const clipMenu = useContextMenu("Clip", (clip: Clip) => [
//     { label: "Rename", shortcut: "F2", onSelect: () => rename(clip) },
//     "separator",
//     { label: "Loop", checked: clip.loop !== undefined, onSelect: () => toggleLoop(clip) },
//   ]);
//   <div onContextMenu={(event) => clipMenu.open(event, clip)} />
//   {clipMenu.element}
//
// The items are made again on every render, so they follow the project while the menu is open. After Escape or a choice
// the focus is back where it was, before the chosen item runs. Items that act on a selection use selectionForMenu().
import { type ReactNode, useCallback, useState } from "react";
import { ContextMenu, type ContextMenuItem } from "./ContextMenu";

/** What the menu needs of a `contextmenu` event, React's or the browser's. */
interface MenuEvent {
  clientX: number;
  clientY: number;
  currentTarget: EventTarget | null;
  preventDefault(): void;
  stopPropagation(): void;
}

/** Where a menu opens: at the mouse, or below the element when it was opened from the keyboard without a position. */
export function menuPoint({ clientX, clientY, currentTarget }: MenuEvent): { x: number; y: number } {
  if (clientX !== 0 || clientY !== 0 || !(currentTarget instanceof Element))
    return { x: clientX, y: clientY };
  const { left, bottom } = currentTarget.getBoundingClientRect();
  return { x: left, y: bottom };
}

interface OpenMenu<T> {
  x: number;
  y: number;
  target: T;
  focused: Element | null;
}

export function useContextMenu<T>(
  label: string,
  itemsFor: (target: T) => readonly ContextMenuItem[],
  { keepFocus = false }: { keepFocus?: boolean } = {},
): {
  /** Opens the menu for `target`; no menu of an element around it opens. */
  open: (event: MenuEvent, target: T) => void;
  /** Render this anywhere: the menu is drawn on top of the page. */
  element: ReactNode;
} {
  const [menu, setMenu] = useState<OpenMenu<T> | null>(null);
  const open = useCallback((event: MenuEvent, target: T): void => {
    event.preventDefault();
    event.stopPropagation();
    setMenu({ ...menuPoint(event), target, focused: document.activeElement });
  }, []);
  const element =
    menu === null ? null : (
      <ContextMenu
        x={menu.x}
        y={menu.y}
        label={label}
        items={itemsFor(menu.target)}
        keepFocus={keepFocus}
        onClose={(reason) => {
          setMenu(null);
          if (reason !== "leave" && !keepFocus && menu.focused instanceof HTMLElement)
            menu.focused.focus({ preventScroll: true });
        }}
      />
    );
  return { open, element };
}
