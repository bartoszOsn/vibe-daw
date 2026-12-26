// A right-click menu for one kind of target (T-157), e.g. a clip:
//
//   const clipMenu = useContextMenu("Clip", (clipId: string) => {
//     const clip = clips.find(({ id }) => id === clipId);
//     return [
//       { label: "Rename", shortcut: "F2", disabled: clip === undefined, onSelect: () => rename(clipId) },
//       "separator",
//       { label: "Loop", checked: clip?.loop !== undefined, onSelect: () => toggleLoop(clipId) },
//     ];
//   });
//   <div onContextMenu={(event) => clipMenu.open(event, clip.id)} />
//   {clipMenu.element}
//
// The target is kept from the moment the menu opened, while the items are made again on every render. So the target is an
// id, and itemsFor looks up what it needs: then the items follow the project, e.g. an agent's change, while the menu is
// open. When the menu closes, the focus goes back to where it was (before a chosen item runs), except after a click
// elsewhere. Items that act on a selection use selectionForMenu().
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
  /** Opens the menu for `target`, an id (see above); no menu of an element around it opens. */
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
