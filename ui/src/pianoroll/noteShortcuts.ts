// Keys of the note editor while it has focus (T-031).
import type { KeyboardEvent as ReactKeyboardEvent } from "react";
import type { EditContext } from "./tools/gesture";

/**
 * Keys the note editor always consumes while it has focus, even when it does nothing with them (no notes
 * selected, notes loading, a drag in progress): Delete/Backspace and Ctrl/Cmd+D/E are arrangement clip
 * shortcuts, which must never act on the clip selection behind the piano roll.
 */
export function isReservedKey(event: ReactKeyboardEvent<HTMLElement>): boolean {
  const command = event.ctrlKey || event.metaKey;
  const key = event.key.toLowerCase();
  if (command) return !event.altKey && (key === "d" || key === "e");
  return !event.altKey && (event.key === "Delete" || event.key === "Backspace");
}

/** Runs the shortcut of a key press; false if the key is not one of the note editor's. */
export function runNoteShortcut(event: ReactKeyboardEvent<HTMLElement>, context: EditContext): boolean {
  const { commands, snapStep, setSelected, setMode } = context;
  const command = event.ctrlKey || event.metaKey;
  const hasSelection = context.selected.size > 0;
  const key = event.key;
  if (command && !event.altKey && !event.shiftKey && (key === "a" || key === "A")) {
    setSelected(new Set(context.engineNotes.map((note) => note.id)));
  } else if (command && !event.altKey && !event.shiftKey && (key === "u" || key === "U")) {
    if (!event.repeat) commands.quantize();
  } else if (command || event.altKey) {
    return false;
  } else if (key === "Delete" || key === "Backspace") {
    if (hasSelection && !event.repeat) commands.removeSelected();
  } else if (key === "Escape" && hasSelection) {
    setSelected(new Set());
  } else if ((key === "b" || key === "B") && !event.shiftKey) {
    if (!event.repeat) setMode((value) => (value === "draw" ? "select" : "draw"));
  } else if (key === "ArrowLeft" && hasSelection) {
    commands.moveSelected(-snapStep, 0);
  } else if (key === "ArrowRight" && hasSelection) {
    commands.moveSelected(snapStep, 0);
  } else if (key === "ArrowUp" && hasSelection) {
    commands.moveSelected(0, event.shiftKey ? 12 : 1);
  } else if (key === "ArrowDown" && hasSelection) {
    commands.moveSelected(0, event.shiftKey ? -12 : -1);
  } else {
    return false;
  }
  return true;
}
