const GAP_PX = 4;

/** Puts a `position: fixed` box below `anchor`, or above it where there is no room, inside the window. */
export function placeNextTo(box: HTMLElement, anchor: Element): void {
  const at = anchor.getBoundingClientRect();
  const { width, height } = box.getBoundingClientRect();
  const below = at.bottom + GAP_PX;
  const top = below + height <= window.innerHeight ? below : at.top - height - GAP_PX;
  box.style.left = `${String(Math.max(0, Math.min(at.left, window.innerWidth - width - GAP_PX)))}px`;
  box.style.top = `${String(Math.max(0, top))}px`;
}
