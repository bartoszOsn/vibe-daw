// Minimal context menu (WAI-ARIA menu pattern): opens at a point, focuses its first item, arrow keys /
// Home / End move between items, Enter or click runs one, Escape, Tab, a click outside or a scroll closes it.
import { useEffect, useLayoutEffect, useRef, useState } from "react";

export interface ContextMenuItem {
  label: string;
  /** Shortcut hint shown on the right, e.g. "Ctrl+T". */
  shortcut?: string;
  disabled?: boolean;
  /** Text to read, e.g. the version: cannot be chosen, but is not greyed out like a disabled item. */
  isNote?: boolean;
  onSelect: () => void;
}

export function ContextMenu({
  x,
  y,
  label,
  items,
  onClose,
}: {
  /** Viewport position (client px) of the top-left corner. */
  x: number;
  y: number;
  label: string;
  items: readonly ContextMenuItem[];
  /** Closes the menu; `restoreFocus` is true when closed with Escape (focus goes back to the owner). */
  onClose: (restoreFocus: boolean) => void;
}) {
  const menuRef = useRef<HTMLDivElement>(null);
  // Position kept inside the viewport once the menu's size is known.
  const [position, setPosition] = useState({ left: x, top: y });

  useLayoutEffect(() => {
    const menu = menuRef.current;
    if (menu === null) return;
    const { width, height } = menu.getBoundingClientRect();
    setPosition({
      left: Math.max(0, Math.min(x, window.innerWidth - width)),
      top: Math.max(0, Math.min(y, window.innerHeight - height)),
    });
    // With every item disabled (e.g. while disconnected) the menu itself takes focus, so Escape and the
    // arrow keys still reach it.
    (menu.querySelector<HTMLElement>('[role="menuitem"]:not([disabled])') ?? menu).focus();
  }, [x, y]);

  useEffect(() => {
    const onPointerDown = (event: PointerEvent): void => {
      if (event.target instanceof Node && menuRef.current?.contains(event.target)) return;
      onClose(false);
    };
    const onScroll = (): void => onClose(false);
    window.addEventListener("pointerdown", onPointerDown, true);
    window.addEventListener("scroll", onScroll, true);
    window.addEventListener("blur", onScroll);
    return () => {
      window.removeEventListener("pointerdown", onPointerDown, true);
      window.removeEventListener("scroll", onScroll, true);
      window.removeEventListener("blur", onScroll);
    };
  }, [onClose]);

  const moveFocus = (step: number | "first" | "last"): void => {
    const enabled = Array.from(
      menuRef.current?.querySelectorAll<HTMLElement>('[role="menuitem"]:not([disabled])') ?? [],
    );
    if (enabled.length === 0) return;
    const current = enabled.findIndex((item) => item === document.activeElement);
    const next =
      step === "first"
        ? 0
        : step === "last"
          ? enabled.length - 1
          : (current + step + enabled.length) % enabled.length;
    enabled[next]?.focus();
  };

  return (
    <div
      ref={menuRef}
      className="context-menu"
      role="menu"
      aria-label={label}
      tabIndex={-1}
      style={{ left: position.left, top: position.top }}
      onContextMenu={(event) => event.preventDefault()}
      onKeyDown={(event) => {
        const actions: Record<string, () => void> = {
          ArrowDown: () => moveFocus(1),
          ArrowUp: () => moveFocus(-1),
          Home: () => moveFocus("first"),
          End: () => moveFocus("last"),
          Escape: () => onClose(true),
          Tab: () => onClose(false),
        };
        const action = actions[event.key];
        if (action === undefined) return;
        event.preventDefault();
        event.stopPropagation();
        action();
      }}
    >
      {items.map((item) => (
        <button
          key={item.label}
          type="button"
          role="menuitem"
          className={item.isNote === true ? "context-menu-item context-menu-note" : "context-menu-item"}
          disabled={item.disabled === true || item.isNote === true}
          onClick={() => {
            onClose(false);
            item.onSelect();
          }}
        >
          <span>{item.label}</span>
          {item.shortcut === undefined ? null : <kbd className="context-menu-shortcut">{item.shortcut}</kbd>}
        </button>
      ))}
    </div>
  );
}
