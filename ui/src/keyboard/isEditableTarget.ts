/**
 * True for elements where keys type text or pick an option (inputs, text areas, selects, contenteditable).
 * Global shortcuts (Space for play/stop, Ctrl+T / Ctrl+Shift+T, zoom keys) ignore keys aimed at them.
 */
export function isEditableTarget(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) return false;
  return target.isContentEditable || ["INPUT", "TEXTAREA", "SELECT"].includes(target.tagName);
}
