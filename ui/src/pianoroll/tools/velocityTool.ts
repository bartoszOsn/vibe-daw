// Velocity lane: a drag on a bar sets the velocity to the value under the pointer.
import { type DragEdit, dragUpdates, velocityAt } from "../noteEditing";
import { contentOrigin } from "../noteRange";
import type { EditContext, PointerGesture, Press } from "./gesture";

/** Horizontal distance (px) within which a velocity lane press grabs a note's velocity bar. */
const VELOCITY_HIT_PX = 5;

export function startVelocityDrag(
  context: EditContext,
  press: Press,
  lane: HTMLElement,
): PointerGesture | null {
  const { clip, rangeStart, pixelsPerBeat, selected } = context;
  const origin = contentOrigin(clip);
  const shown = context.currentNotes();
  // Velocity bars sit at the note starts; grab the nearest one(s) (a chord shares one x).
  const distance = (start: number): number =>
    Math.abs((origin + start - rangeStart) * pixelsPerBeat - press.x);
  let nearest = Infinity;
  for (const note of shown) nearest = Math.min(nearest, distance(note.start));
  if (nearest > VELOCITY_HIT_PX) return null;
  const hits = shown.filter((note) => distance(note.start) <= nearest + 0.5);
  // A bar of a selected note changes the whole selection; otherwise just the notes under the pointer.
  const grabsSelection = hits.some((note) => selected.has(note.id));
  const ids: ReadonlySet<string> = grabsSelection ? selected : new Set(hits.map((note) => note.id));
  if (!grabsSelection) context.setSelected(ids);

  // The lane's measured height (its top border is outside), the same one the bars are drawn with.
  let edit: Extract<DragEdit, { kind: "velocity" }> = {
    kind: "velocity",
    ids,
    velocity: velocityAt(press.y, lane.clientHeight),
  };
  context.setDrag(edit);
  return {
    kind: "velocity",
    move(now, point) {
      const velocity = velocityAt(point.y, lane.clientHeight);
      if (velocity === edit.velocity) return;
      edit = { ...edit, velocity };
      now.setDrag(edit);
    },
    end(now, commit) {
      now.setDrag(null);
      if (!commit) return;
      now.commands.updateNotes(dragUpdates(edit, now.currentNotes(), now.clip), "change the velocity");
    },
  };
}
