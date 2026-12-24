// The tool for a press in the note area, and double clicks (T-172): on empty space a double click adds a note, on
// a note it deletes that note. It is decided when the second click ends, so both presses can still become a
// drag. The clicks themselves send no command and make no sound; what they did to the selection is taken back.
//
// Detected here and not with the browser's dblclick event, because the target of the first click matters: in
// draw mode the note added by the first click is under the mouse at the second one and must stay.
import { startBoxSelect } from "./boxSelectTool";
import { addNoteAt, startDraw } from "./drawTool";
import { type EditContext, type GridPress, type PointerGesture, beatPitchAt, dragDetector } from "./gesture";
import { startNoteDrag } from "./noteDragTool";

/** Two clicks this close in time and place are a double click (the time as in the automation lanes). */
const DOUBLE_CLICK_MS = 500;
const DOUBLE_CLICK_PX = 4;

/** True on a new note that is still on its way to the engine. */
function isOnAddedNote(context: EditContext, press: GridPress): boolean {
  const [songBeat, pitch] = beatPitchAt(context, press);
  const beat = songBeat - context.clip.start;
  return context
    .currentAddedNotes()
    .some((note) => note.pitch === pitch && beat >= note.start && beat < note.start + note.length);
}

/** Remembers the last click until the next press. */
export interface ClickMemory {
  last: { press: GridPress; selectedBefore: ReadonlySet<string> } | null;
}

function startTool(context: EditContext, press: GridPress): PointerGesture | null {
  if (press.noteId !== null) return startNoteDrag(context, press);
  return context.mode === "draw" ? startDraw(context, press) : startBoxSelect(context, press);
}

export function startGridTool(
  context: EditContext,
  press: GridPress,
  clicks: ClickMemory,
): PointerGesture | null {
  const { last } = clicks;
  clicks.last = null;
  // Such a note cannot be edited yet, and a press on it is not one on empty space: quick clicks would add more
  // notes on top of it.
  if (press.noteId === null && isOnAddedNote(context, press)) return null;
  const isSecond =
    last !== null &&
    press.time - last.press.time < DOUBLE_CLICK_MS &&
    Math.hypot(press.x - last.press.x, press.y - last.press.y) < DOUBLE_CLICK_PX;
  const isDouble = isSecond && press.noteId === last.press.noteId && !press.additive;
  // The first click has added a note. It is not here when it is shorter than the grid cell.
  if (isDouble && press.noteId === null && context.mode === "draw") return null;

  const selectedBefore = context.selected;
  const tool = startTool(context, press);
  // With Shift or Ctrl every click counts for the selection. A second click on something else (the note that
  // the first one added) starts no new double click, so a triple click does not delete the note.
  if (tool === null || press.additive || (isSecond && !isDouble)) return tool;

  const isDrag = dragDetector(press);
  let dragged = false;
  return {
    kind: tool.kind,
    move(now, point) {
      dragged ||= isDrag(point);
      tool.move(now, point);
    },
    end(now, commit) {
      if (!commit || dragged) {
        tool.end(now, commit);
      } else if (!isDouble) {
        tool.end(now, true);
        clicks.last = { press, selectedBefore };
      } else {
        tool.end(now, false);
        const { noteId } = press;
        if (noteId === null) {
          addNoteAt(now, press);
        } else {
          now.setSelected(new Set([...last.selectedBefore].filter((id) => id !== noteId)));
          now.commands.removeNotes([noteId], "delete the note");
        }
      }
    },
  };
}
