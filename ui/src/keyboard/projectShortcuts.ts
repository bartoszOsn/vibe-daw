// Keyboard shortcuts of the File/Edit commands (T-034), shared by the app's shortcut handler (useProjectCommands)
// and the controls that swallow undo/redo during a drag (AutomationRow, LiveGesture).

export type ProjectCommand = "new" | "open" | "save" | "saveAs" | "undo" | "redo";

/** Maps a key press to a File/Edit command: Ctrl+Z undo, Ctrl+Shift+Z and Ctrl+Y redo, Ctrl+N/O/S, Ctrl+Shift+S
    (Cmd instead of Ctrl on macOS; either modifier is accepted, as for the other app shortcuts). */
export function commandForKey(event: KeyboardEvent): ProjectCommand | null {
  if (!(event.ctrlKey || event.metaKey) || event.altKey) return null;
  const key = event.key.toLowerCase();
  if (key === "z") return event.shiftKey ? "redo" : "undo";
  if (key === "y" && !event.shiftKey) return "redo";
  if (key === "s") return event.shiftKey ? "saveAs" : "save";
  if (event.shiftKey) return null;
  if (key === "n") return "new";
  if (key === "o") return "open";
  return null;
}
