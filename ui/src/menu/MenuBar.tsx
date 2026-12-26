// App menu bar (T-034): File (New, Open…, Save, Save As…, Export Audio… from T-085), Edit (Undo, Redo with the names of the steps they
// would undo or redo), Options (Preferences…, T-076, as in Ableton Live on Windows) and, in the desktop app only, Help
// (the app's version and, in a staging app, Developer Tools, T-221). The menus reuse the context menu (WAI-ARIA menu pattern) opened below their button.
// The bar itself is a navigation landmark with plain menu buttons (aria-haspopup), not a WAI-ARIA menubar:
// Tab moves between the menu buttons, Enter/Space/ArrowDown open a menu.
import type { EditGetHistoryResult } from "@vibe-daw/schema";
import { useEffect, useLayoutEffect, useRef, useState } from "react";
import { ContextMenu, type ContextMenuItem, type MenuCloseReason } from "../components/ContextMenu";
import { getVibeNative, type VibeNative } from "../shell/vibeNative";
import "./menuBar.css";
import { type ProjectCommands, shortcutLabel } from "./useProjectCommands";

type MenuName = "File" | "Edit" | "Options" | "Help";

interface OpenMenu {
  name: MenuName;
  x: number;
  y: number;
  /** Edit menu: what undo/redo would do (null = unknown). */
  history: EditGetHistoryResult | null;
}

/** "Undo" plus the step's name, e.g. "Undo track.create" or "Undo Delete clips". */
function stepLabel(action: "Undo" | "Redo", description: string | undefined): string {
  return description === undefined ? action : `${action} ${description}`;
}

function openDevTools(native: VibeNative): void {
  void native.openDevTools?.().then((opened) => {
    if (!opened) console.error("Developer Tools could not be opened.");
  });
}

function helpItems(native: VibeNative | null): ContextMenuItem[] {
  const version = { label: `Vibe DAW ${native?.appInfo?.version ?? ""}`, isNote: true, onSelect: () => {} };
  if (native?.openDevTools === undefined) return [version];
  return [{ label: "Developer Tools", shortcut: "F12", onSelect: () => openDevTools(native) }, version];
}

function menuItems(
  open: OpenMenu,
  commands: ProjectCommands,
  connected: boolean,
  canEdit: boolean,
  onExportAudio: () => void,
  onPreferences: () => void,
): ContextMenuItem[] {
  if (open.name === "Help") return helpItems(getVibeNative());
  if (open.name === "Options") {
    return [
      {
        label: "Preferences…",
        shortcut: shortcutLabel(","),
        disabled: !connected,
        onSelect: onPreferences,
      },
    ];
  }
  if (open.name === "File") {
    return [
      {
        label: "New",
        shortcut: shortcutLabel("N"),
        disabled: !connected,
        onSelect: () => commands.run("new"),
      },
      {
        label: "Open…",
        shortcut: shortcutLabel("O"),
        disabled: !connected,
        onSelect: () => commands.run("open"),
      },
      {
        label: "Save",
        shortcut: shortcutLabel("S"),
        disabled: !canEdit,
        onSelect: () => commands.run("save"),
      },
      {
        label: "Save As…",
        shortcut: shortcutLabel("Shift+S"),
        disabled: !canEdit,
        onSelect: () => commands.run("saveAs"),
      },
      {
        label: "Export Audio…",
        shortcut: shortcutLabel("Shift+R"),
        disabled: !canEdit,
        onSelect: onExportAudio,
      },
    ];
  }
  const { history } = open;
  return [
    {
      label: stepLabel("Undo", history?.undoDescription),
      shortcut: shortcutLabel("Z"),
      disabled: !canEdit || history?.canUndo === false,
      onSelect: () => commands.run("undo"),
    },
    {
      label: stepLabel("Redo", history?.redoDescription),
      shortcut: shortcutLabel("Shift+Z"),
      disabled: !canEdit || history?.canRedo === false,
      onSelect: () => commands.run("redo"),
    },
  ];
}

export function MenuBar({
  commands,
  connected,
  canEdit,
  onExportAudio,
  onPreferences,
}: {
  commands: ProjectCommands;
  connected: boolean;
  canEdit: boolean;
  /** File > Export Audio… (T-085). */
  onExportAudio: () => void;
  /** Options > Preferences… (T-076). */
  onPreferences: () => void;
}) {
  const [open, setOpen] = useState<OpenMenu | null>(null);
  // A click on the button of the open menu closes it: the menu closes itself on the pointerdown outside it,
  // so remember a pointerdown on that button to not reopen the menu on the click that follows.
  const closedByPointer = useRef<{ name: MenuName; time: number } | null>(null);
  // Latest request, so a slow edit.getHistory reply never opens a menu the user already left.
  const request = useRef(0);
  const buttons = useRef<Partial<Record<MenuName, HTMLButtonElement | null>>>({});

  const show = async (name: MenuName, button: HTMLElement): Promise<void> => {
    const sequence = ++request.current;
    const history = name === "Edit" && canEdit ? await commands.history() : null;
    if (sequence !== request.current) return;
    const bounds = button.getBoundingClientRect();
    setOpen({ name, x: bounds.left, y: bounds.bottom, history });
  };

  const menus: readonly MenuName[] =
    getVibeNative()?.appInfo === undefined
      ? ["File", "Edit", "Options"]
      : ["File", "Edit", "Options", "Help"];

  // The WebView's own shortcuts are off (T-157), so the staging app handles F12 itself: everywhere, also in dialogs.
  useEffect(() => {
    const native = getVibeNative();
    if (native?.openDevTools === undefined) return;
    const onKeyDown = (event: KeyboardEvent): void => {
      if (event.key !== "F12" || event.repeat) return;
      event.preventDefault();
      openDevTools(native);
    };
    window.addEventListener("keydown", onKeyDown, true);
    return () => window.removeEventListener("keydown", onKeyDown, true);
  }, []);

  const openName = open?.name ?? null;
  // A layout effect, so this capturing listener is registered before the menu's own (a passive effect) and
  // still runs when the menu's listener closes the menu.
  useLayoutEffect(() => {
    if (openName === null) return;
    const onPointerDown = (event: PointerEvent): void => {
      if (event.target instanceof Node && buttons.current[openName]?.contains(event.target))
        closedByPointer.current = { name: openName, time: performance.now() };
    };
    window.addEventListener("pointerdown", onPointerDown, true);
    return () => window.removeEventListener("pointerdown", onPointerDown, true);
  }, [openName]);

  const close = (reason: MenuCloseReason): void => {
    if (open !== null && reason === "escape") buttons.current[open.name]?.focus();
    request.current += 1;
    setOpen(null);
  };

  return (
    <nav className="menubar" aria-label="Application menu">
      {menus.map((name) => (
        <button
          key={name}
          ref={(element) => {
            buttons.current[name] = element;
          }}
          type="button"
          className="menubar-item"
          aria-haspopup="menu"
          aria-expanded={open?.name === name}
          onClick={(event) => {
            const closed = closedByPointer.current;
            closedByPointer.current = null;
            if (closed !== null && closed.name === name && performance.now() - closed.time < 500) return;
            void show(name, event.currentTarget);
          }}
          onKeyDown={(event) => {
            if (event.key !== "ArrowDown") return;
            event.preventDefault();
            void show(name, event.currentTarget);
          }}
        >
          {name}
        </button>
      ))}
      {open === null ? null : (
        <ContextMenu
          x={open.x}
          y={open.y}
          label={open.name}
          items={menuItems(open, commands, connected, canEdit, onExportAudio, onPreferences)}
          onClose={close}
        />
      )}
    </nav>
  );
}
