// The menu of every text field (T-157): Cut, Copy, Paste and Select All, in place of the browser's. Mounted once.
// The field keeps the focus, because many fields apply their text and close when they lose it. The edits go through
// the browser's editing commands, so Ctrl+Z in the field undoes them and React sees them like typing.
import { useEffect } from "react";
import { shortcutLabel } from "../menu/useProjectCommands";
import { getVibeNative } from "../shell/vibeNative";
import type { ContextMenuItem } from "./ContextMenu";
import { useContextMenu } from "./useContextMenu";

const TEXT_INPUT_TYPES = new Set(["text", "search", "number", "email", "password", "tel", "url"]);

type TextField = HTMLInputElement | HTMLTextAreaElement;

interface FieldState {
  field: TextField;
  hasText: boolean;
  hasSelection: boolean;
  editable: boolean;
}

function textFieldOf(target: EventTarget | null): TextField | null {
  if (target instanceof HTMLTextAreaElement) return target;
  return target instanceof HTMLInputElement && TEXT_INPUT_TYPES.has(target.type) ? target : null;
}

function hasSelection(field: TextField): boolean {
  if (field.type === "password") return false; // cannot be copied
  // Number fields do not tell their selection.
  if (field.selectionStart === null) return (window.getSelection()?.toString() ?? "") !== "";
  return field.selectionStart !== field.selectionEnd;
}

/**
 * The text on the clipboard. The desktop app reads it itself: a WebView would ask the user for permission, or refuse.
 * A browser may ask.
 */
async function readClipboard(): Promise<string> {
  const native = getVibeNative();
  if (native?.readClipboardText !== undefined) return native.readClipboardText();
  return navigator.clipboard.readText();
}

function edit(field: TextField, command: "cut" | "copy" | "selectAll"): void {
  if (document.activeElement === field) document.execCommand(command);
}

async function paste(field: TextField): Promise<void> {
  const text = await readClipboard();
  if (text === "" || document.activeElement !== field) return;
  const inserted = field instanceof HTMLInputElement ? text.replace(/[\r\n]+/g, " ") : text;
  document.execCommand("insertText", false, inserted);
}

export function TextFieldMenu({ onError }: { onError: (message: string) => void }) {
  const itemsFor = ({ field, hasText, hasSelection: selected, editable }: FieldState): ContextMenuItem[] => [
    {
      label: "Cut",
      shortcut: shortcutLabel("X"),
      disabled: !editable || !selected,
      onSelect: () => edit(field, "cut"),
    },
    { label: "Copy", shortcut: shortcutLabel("C"), disabled: !selected, onSelect: () => edit(field, "copy") },
    {
      label: "Paste",
      shortcut: shortcutLabel("V"),
      disabled: !editable,
      onSelect: () => {
        paste(field).catch(() =>
          onError(`The clipboard cannot be read here; paste with ${shortcutLabel("V")}.`),
        );
      },
    },
    "separator",
    {
      label: "Select All",
      shortcut: shortcutLabel("A"),
      disabled: !hasText,
      onSelect: () => edit(field, "selectAll"),
    },
  ];
  const { open, element } = useContextMenu("Text", itemsFor, { keepFocus: true });

  // Before the menus of the elements around the field (a track's name is edited inside its header).
  useEffect(() => {
    const onContextMenu = (event: MouseEvent): void => {
      const field = textFieldOf(event.target);
      if (field === null) return;
      if (document.activeElement !== field) field.focus({ preventScroll: true });
      open(event, {
        field,
        hasText: field.value !== "",
        hasSelection: hasSelection(field),
        editable: field.matches(":read-write"),
      });
    };
    window.addEventListener("contextmenu", onContextMenu, true);
    return () => window.removeEventListener("contextmenu", onContextMenu, true);
  }, [open]);

  return element;
}
