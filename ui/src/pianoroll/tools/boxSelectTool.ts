// Select mode: a drag over empty space selects the notes inside the rectangle; a click clears the selection.
import { notesInBox, sameIds } from "../noteEditing";
import { type EditContext, type GridPress, type PointerGesture, beatPitchAt, dragDetector } from "./gesture";

export function startBoxSelect(context: EditContext, press: GridPress): PointerGesture {
  /** What was selected before and stays selected (with Shift or Ctrl). */
  const base: ReadonlySet<string> = press.additive ? new Set(context.selected) : new Set();
  const isDrag = dragDetector(press);
  let dragged = false;
  return {
    kind: "select",
    move(now, point) {
      if (!isDrag(point)) return;
      dragged = true;
      const left = Math.min(press.x, point.x);
      const top = Math.min(press.y, point.y);
      const right = Math.max(press.x, point.x);
      const bottom = Math.max(press.y, point.y);
      const rect = { left, top, width: right - left, height: bottom - top };
      now.setBox((shown) =>
        shown !== null &&
        shown.left === rect.left &&
        shown.top === rect.top &&
        shown.width === rect.width &&
        shown.height === rect.height
          ? shown
          : rect,
      );
      const [startSong, highPitch] = beatPitchAt(now, { x: left, y: top });
      const [endSong, lowPitch] = beatPitchAt(now, { x: right, y: bottom });
      const inside = notesInBox(now.engineNotes, {
        startBeat: startSong - now.clip.start,
        endBeat: endSong - now.clip.start,
        lowPitch,
        highPitch,
      });
      const next = new Set([...base, ...inside]);
      now.setSelected((ids) => (sameIds(ids, next) ? ids : next));
    },
    end(now, commit) {
      now.setBox(null);
      if (!dragged && commit) now.setSelected(new Set(base));
    },
  };
}
