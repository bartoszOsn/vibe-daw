// Press on a note: selects it; a drag moves the selected notes, copies them while Ctrl is held (T-173), or resizes
// them from the pressed edge. The drag is kept as a change relative to the dragged notes (DragEdit) and applied to the
// latest notes, for the preview and for the command sent on release.
//
// Ctrl also adds the pressed note to the selection, but that is for clicks: a drag that starts with Ctrl on a note
// that was not selected takes only this note.
//
// A resize makes the pressed note's new length the length of the next clicked note (T-172).
//
// Of the moved notes only the pressed one sounds, once for every new pitch (T-170).
import {
  type DragEdit,
  type GridStep,
  type NoteDelta,
  clampMove,
  dragCopies,
  dragUpdates,
  sameDragEdit,
  snapDrag,
  snapMove,
} from "../noteEditing";
import { rememberNoteLength } from "../lastNoteLength";
import { contentOrigin, notesRange } from "../noteRange";
import {
  type EditContext,
  type GridPress,
  type NoteZone,
  type PointerGesture,
  dragDetector,
  gridStep,
} from "./gesture";

const DRAG_KINDS = { start: "resizeStart", body: "move", end: "resize" } as const satisfies Record<
  NoteZone,
  DragEdit["kind"]
>;

export function startNoteDrag(context: EditContext, press: GridPress): PointerGesture | null {
  const id = press.noteId;
  // The pressed note as shown at the press; the grid snaps its start, or its end when that is dragged.
  const anchor = context.currentNotes().find((note) => note.id === id);
  if (anchor === undefined) return null;
  const wasSelected = context.selected.has(anchor.id);
  let ids: ReadonlySet<string> =
    wasSelected || press.additive ? new Set([...context.selected, anchor.id]) : new Set([anchor.id]);
  context.setSelected(ids);

  const kind = DRAG_KINDS[press.zone];
  const isDrag = dragDetector(press);
  let dragged = false;
  let edit: DragEdit | null = null;
  let heardPitch = anchor.pitch;

  const soundNewPitch = (now: EditContext, delta: NoteDelta, step: GridStep): void => {
    const moved = now.currentNotes().filter((note) => ids.has(note.id));
    const grabbed = moved.find((note) => note.id === anchor.id);
    if (grabbed === undefined) return;
    // Limited to the pitch range like the notes themselves.
    const pitch = grabbed.pitch + clampMove(moved, delta, notesRange(now.clip), step).semitones;
    if (pitch === heardPitch) return;
    heardPitch = pitch;
    now.preview?.slide(pitch, grabbed.velocity);
  };

  return {
    get kind() {
      if (kind !== "move") return "resize";
      return edit?.kind === "copy" ? "copy" : "move";
    },
    move(now, point) {
      if (!isDrag(point)) return;
      if (!dragged && kind === "move" && press.copy && !wasSelected) {
        ids = new Set([anchor.id]);
        now.setSelected(ids);
      }
      dragged = true;
      const step = gridStep(now, point);
      const rawBeats = (point.x - press.x) / now.pixelsPerBeat;
      let next: DragEdit;
      if (kind === "move") {
        // The dragged note's start snaps to the grid; the others keep their distance to it.
        const beats = snapMove(contentOrigin(now.clip) + anchor.start, rawBeats, step);
        const semitones = -Math.round((point.y - press.y) / now.rowHeight);
        next = { kind: point.copy ? "copy" : "move", ids, delta: { beats, semitones }, step };
      } else {
        // The dragged edge snaps to the grid; that edge of every selected note moves by the same amount.
        const edge = contentOrigin(now.clip) + anchor.start + (kind === "resize" ? anchor.length : 0);
        next = { kind, ids, deltaBeats: snapDrag(edge, rawBeats, step), step };
      }
      if (sameDragEdit(edit, next)) return;
      edit = next;
      now.setDrag(next);
      if ("delta" in next) soundNewPitch(now, next.delta, step);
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
      if (edit.kind === "copy") {
        const copies = dragCopies(edit, now.currentNotes(), now.clip);
        if (copies.length > 0) now.clipboard.addCopies(copies, "copy");
        return;
      }
      // Applied to the latest notes: an agent's change to the dragged notes during the drag is kept, and
      // notes deleted meanwhile are left out.
      const updates = dragUpdates(edit, now.currentNotes(), now.clip);
      now.commands.updateNotes(updates, kind === "move" ? "move the notes" : "resize the notes");
      const length = updates.find((update) => update.id === anchor.id)?.length;
      if (length !== undefined) rememberNoteLength(length);
    },
  };
}
