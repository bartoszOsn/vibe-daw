// Press on a note: selects it; a drag moves the selected notes, or resizes them from the right edge. The drag
// is kept as a change relative to the dragged notes (DragEdit) and applied to the latest notes, for the
// preview and for the command sent on release.
import { type DragEdit, dragUpdates, roundBeats, sameDragEdit, snapNearest } from "../noteEditing";
import { type EditContext, type GridPress, type PointerGesture, dragDetector } from "./gesture";

export function startNoteDrag(context: EditContext, press: GridPress): PointerGesture | null {
  const id = press.noteId;
  // The pressed note as shown at the press; the grid snaps its start (move) or end (resize).
  const anchor = context.currentNotes().find((note) => note.id === id);
  if (anchor === undefined) return null;
  const wasSelected = context.selected.has(anchor.id);
  const ids: ReadonlySet<string> =
    wasSelected || press.additive ? new Set([...context.selected, anchor.id]) : new Set([anchor.id]);
  context.setSelected(ids);

  const kind = press.onEdge ? "resize" : "move";
  const isDrag = dragDetector(press);
  let dragged = false;
  let edit: DragEdit | null = null;
  return {
    move(now, point) {
      if (!isDrag(point)) return;
      dragged = true;
      const { clip, snapStep } = now;
      const rawBeats = (point.x - press.x) / now.pixelsPerBeat;
      let next: DragEdit;
      if (kind === "move") {
        // The dragged note's start snaps to the grid; the others keep their distance to it.
        const anchorSong = clip.start + anchor.start;
        const beats = roundBeats(snapNearest(anchorSong + rawBeats, snapStep) - anchorSong);
        const semitones = -Math.round((point.y - press.y) / now.rowHeight);
        next = { kind, ids, delta: { beats, semitones } };
      } else {
        // The dragged note's end snaps to the grid; every selected note changes length by the same amount.
        const anchorEnd = clip.start + anchor.start + anchor.length;
        next = {
          kind,
          ids,
          deltaBeats: roundBeats(snapNearest(anchorEnd + rawBeats, snapStep) - anchorEnd),
        };
      }
      if (sameDragEdit(edit, next)) return;
      edit = next;
      now.setDrag(next);
    },
    end(now, commit) {
      now.setDrag(null);
      if (!commit) return;
      if (!dragged) {
        // A click on a note that was already selected selects it alone, or drops it from the selection.
        if (!wasSelected) return;
        now.setSelected((selected) => {
          if (!press.additive) return new Set([anchor.id]);
          const rest = new Set(selected);
          rest.delete(anchor.id);
          return rest;
        });
        return;
      }
      if (edit === null) return;
      // Applied to the latest notes: an agent's change to the dragged notes during the drag is kept, and
      // notes deleted meanwhile are left out.
      now.commands.updateNotes(
        dragUpdates(edit, now.currentNotes(), now.clip.length, now.snapStep),
        kind === "move" ? "move the notes" : "resize the notes",
      );
    },
  };
}
