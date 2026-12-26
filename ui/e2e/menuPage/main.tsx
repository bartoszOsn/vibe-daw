// A page for contextMenu.spec.ts (T-157): a menu with everything a menu can contain. The app's own menus get submenus,
// check marks and color rows with T-181 and T-182.
import { useState } from "react";
import { createRoot } from "react-dom/client";
import { disableBrowserMenu } from "../../src/components/browserMenu";
import type { ContextMenuItem } from "../../src/components/ContextMenu";
import { useContextMenu } from "../../src/components/useContextMenu";
import "../../src/theme/tokens.css";
import "../../src/styles.css";

const COLORS = [
  { name: "Red", value: "#FF0000" },
  { name: "Green", value: "#00FF00" },
  { name: "Blue", value: "#0000FF" },
];

function MenuPage() {
  const [log, setLog] = useState<readonly string[]>([]);
  const [looped, setLooped] = useState(true);
  const [color, setColor] = useState("#00FF00");
  const say = (text: string) => (): void => setLog((lines) => [...lines, text]);
  const menu = useContextMenu("Things", (target: string): ContextMenuItem[] => [
    { label: "Cut", shortcut: "Ctrl+X", onSelect: say(`cut ${target}`) },
    { label: "Unavailable", disabled: true, onSelect: say("unavailable") },
    "separator",
    { label: "Loop", checked: looped, onSelect: () => setLooped(!looped) },
    {
      label: "Insert",
      submenu: [
        { label: "MIDI", onSelect: say("insert MIDI") },
        { label: "More", submenu: [{ label: "Deep", onSelect: say("insert deep") }] },
      ],
    },
    { label: "Empty", disabled: true, submenu: [] },
    { label: "Color", colors: COLORS, selected: color, onSelect: setColor },
    { label: "Delete", shortcut: "Del", onSelect: say(`delete ${target}`) },
  ]);
  return (
    <>
      {["one", "two"].map((name) => (
        <button
          key={name}
          type="button"
          style={{ position: "absolute", top: 40, ...(name === "one" ? { left: 40 } : { right: 0 }) }}
          onContextMenu={(event) => menu.open(event, name)}
        >
          {name}
        </button>
      ))}
      {menu.element}
      <output aria-label="Log" style={{ position: "absolute", bottom: 0 }}>
        {[...log, `looped ${String(looped)}`, `color ${color}`].join(", ")}
      </output>
    </>
  );
}

disableBrowserMenu();
const root = document.getElementById("root");
if (root !== null) createRoot(root).render(<MenuPage />);
