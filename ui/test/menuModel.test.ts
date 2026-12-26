// T-157: how the keys move through a menu, also when its items change while it is open.
import { describe, expect, it } from "vitest";
import {
  type ContextMenuItem,
  firstPosition,
  openLevels,
  pressKey,
  selectionForMenu,
} from "../src/components/menuModel";

const action = (label: string, disabled = false): ContextMenuItem => ({
  label,
  disabled,
  onSelect: () => {},
});

describe("T-157 AC3 menu keys", () => {
  const items: ContextMenuItem[] = [
    action("off", true),
    action("first"),
    "separator",
    { label: "sub", submenu: [action("inner off", true), action("inner")] },
    { label: "note", isNote: true, onSelect: () => {} },
  ];

  it("skips separators, notes and disabled items and goes round", () => {
    const start = firstPosition(items);
    expect(start.path).toEqual([1]);
    expect(pressKey(items, start, "ArrowDown")).toMatchObject({ path: [3] });
    expect(pressKey(items, { path: [3], color: 0 }, "ArrowDown")).toMatchObject({ path: [1] });
    expect(pressKey(items, start, "ArrowUp")).toMatchObject({ path: [3] });
    expect(pressKey(items, { path: [-1], color: 0 }, "ArrowUp")).toMatchObject({ path: [3] });
    expect(pressKey(items, start, "End")).toMatchObject({ path: [3] });
  });

  it("opens a submenu on its first enabled item and closes one level at a time", () => {
    const sub = { path: [3], color: 0 };
    for (const key of ["ArrowRight", "Enter", " "])
      expect(pressKey(items, sub, key)).toMatchObject({ path: [3, 1] });
    for (const key of ["ArrowLeft", "Escape"])
      expect(pressKey(items, { path: [3, 1], color: 0 }, key)).toMatchObject({ path: [3] });
    expect(pressKey(items, sub, "Escape")).toBe("cancel");
    for (const path of [[3], [3, 1]]) expect(pressKey(items, { path, color: 0 }, "Tab")).toBe("cancel");
    expect(pressKey(items, sub, "ArrowLeft")).toBeNull();
    expect(pressKey(items, { path: [3, 1], color: 0 }, "Enter")).toBe("choose");
  });

  it("has nothing to choose when everything is disabled, and forgets a submenu that is gone", () => {
    const off = [action("a", true), action("b", true)];
    expect(firstPosition(off).path).toEqual([-1]);
    expect(pressKey(off, { path: [-1], color: 0 }, "ArrowDown")).toMatchObject({ path: [-1] });
    expect(pressKey(off, { path: [0], color: 0 }, "Enter")).toBeNull();
    expect(openLevels(off, [1, 0])).toEqual([off]);
  });
});

describe("T-157 right-click and selection", () => {
  it("keeps a selection that has the item and otherwise selects only the item", () => {
    const selection = new Set(["a", "b"]);
    expect(selectionForMenu(selection, "a")).toBe(selection);
    expect([...selectionForMenu(selection, "c")]).toEqual(["c"]);
  });
});
