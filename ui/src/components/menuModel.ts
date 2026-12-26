// What a context menu contains and how the arrow keys move through it (T-157). No DOM here: ContextMenu.tsx draws it.

export interface MenuAction {
  label: string;
  /** Shortcut hint shown on the right, e.g. "Ctrl+T". */
  shortcut?: string;
  disabled?: boolean;
  /** Something that is on or off: shows a check mark when true. */
  checked?: boolean;
  /** Text to read, e.g. the version: cannot be chosen, but is not greyed out like a disabled item. */
  isNote?: boolean;
  onSelect: () => void;
}

export interface MenuSubmenu {
  label: string;
  disabled?: boolean;
  submenu: readonly ContextMenuItem[];
}

/** A row of color swatches; Left and Right move between them. */
export interface MenuColorRow {
  label: string;
  /** `value` as the commands take it ("#RRGGBB"), `name` is what a screen reader and the tooltip say. */
  colors: readonly { name: string; value: string }[];
  /** The value of the current color, if it is one of them. */
  selected?: string;
  disabled?: boolean;
  onSelect: (value: string) => void;
}

export type ContextMenuItem = "separator" | MenuAction | MenuSubmenu | MenuColorRow;

/**
 * Where the menu is: `path` has the index of an item for every open level, so [2, 0] is the first item of the submenu
 * that item 2 opened. The last index is the active item, -1 for none yet. `color` is the active swatch in a color row.
 */
export interface MenuPosition {
  path: readonly number[];
  color: number;
}

export const isSubmenu = (item: ContextMenuItem | undefined): item is MenuSubmenu =>
  typeof item === "object" && "submenu" in item;
export const isColorRow = (item: ContextMenuItem | undefined): item is MenuColorRow =>
  typeof item === "object" && "colors" in item;

export function isEnabled(item: ContextMenuItem | undefined): boolean {
  if (item === undefined || item === "separator" || item.disabled === true) return false;
  if (isColorRow(item)) return item.colors.length > 0;
  return isSubmenu(item) || item.isNote !== true;
}

/** The right-click rule: a click on a selected item acts on the whole selection, on another item only on that one. */
export function selectionForMenu(selection: ReadonlySet<string>, id: string): ReadonlySet<string> {
  return selection.has(id) ? selection : new Set([id]);
}

/**
 * The items of every open level. Items can change while the menu is open (e.g. the connection is lost), so a level whose
 * submenu is gone or disabled is left out.
 */
export function openLevels(
  items: readonly ContextMenuItem[],
  path: readonly number[],
): (readonly ContextMenuItem[])[] {
  const levels = [items];
  let level = items;
  for (const index of path.slice(0, -1)) {
    const item = level[index];
    if (!isSubmenu(item) || !isEnabled(item)) break;
    level = item.submenu;
    levels.push(level);
  }
  return levels;
}

/** The position on item `index` of the level that `parents` opened. */
export function positionAt(
  items: readonly ContextMenuItem[],
  parents: readonly number[],
  index: number,
): MenuPosition {
  const item = openLevels(items, [...parents, index])[parents.length]?.[index];
  const color = isColorRow(item) ? item.colors.findIndex(({ value }) => value === item.selected) : 0;
  return { path: [...parents, index], color: Math.max(0, color) };
}

/** The first enabled item from `start` in steps of `step`, going round; -1 if there is none. */
function nextEnabled(level: readonly ContextMenuItem[], start: number, step: 1 | -1): number {
  for (let count = 0; count < level.length; count += 1) {
    const index = (start + step * count + level.length * 2) % level.length;
    if (isEnabled(level[index])) return index;
  }
  return -1;
}

export function firstPosition(
  items: readonly ContextMenuItem[],
  parents: readonly number[] = [],
): MenuPosition {
  const level = openLevels(items, [...parents, -1])[parents.length] ?? [];
  return positionAt(items, parents, nextEnabled(level, 0, 1));
}

/** What a key does: a new position, the active item is chosen, or the menu closes ("leave": as if clicked outside). */
export type MenuKeyResult = MenuPosition | "choose" | "escape" | "leave" | null;

export function pressKey(
  items: readonly ContextMenuItem[],
  position: MenuPosition,
  key: string,
): MenuKeyResult {
  const parents = position.path.slice(0, -1);
  const index = position.path.at(-1) ?? -1;
  const level = openLevels(items, position.path)[parents.length] ?? [];
  const item = level[index];
  const to = (next: number): MenuPosition => positionAt(items, parents, next);
  const closeSubmenu = (): MenuPosition | null =>
    parents.length === 0 ? null : positionAt(items, parents.slice(0, -1), parents.at(-1) ?? -1);

  switch (key) {
    case "ArrowDown":
      return to(nextEnabled(level, index + 1, 1));
    case "ArrowUp":
      return to(nextEnabled(level, index < 0 ? level.length - 1 : index - 1, -1));
    case "Home":
      return to(nextEnabled(level, 0, 1));
    case "End":
      return to(nextEnabled(level, level.length - 1, -1));
    case "ArrowRight":
      if (isColorRow(item))
        return { ...position, color: Math.min(position.color + 1, item.colors.length - 1) };
      return isSubmenu(item) && isEnabled(item) ? firstPosition(items, position.path) : null;
    case "ArrowLeft":
      if (isColorRow(item) && position.color > 0) return { ...position, color: position.color - 1 };
      return closeSubmenu();
    case "Enter":
    case " ":
      if (!isEnabled(item)) return null;
      return isSubmenu(item) ? firstPosition(items, position.path) : "choose";
    case "Escape":
      return closeSubmenu() ?? "escape";
    case "Tab":
      return "leave";
    default:
      return null;
  }
}
