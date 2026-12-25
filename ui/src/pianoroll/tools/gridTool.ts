// The tool for a press in the note area, and double clicks (T-172): on empty space a double click adds a note, on
// a note it deletes that note. It is decided when the second click ends, so both presses can still become a
// drag. The clicks themselves send no command and make no sound; what they did to the selection is taken back.
// Quick further clicks in the same place belong to the double click and do nothing (T-173); without that they would
// delete and add the note in turn. Only a drag still works.
//
// Detected here and not with the browser's dblclick event, because the target of the first click matters: in
// draw mode the note added by the first click is under the mouse at the second one and must stay.
import { contentOrigin } from "../noteRange";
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
  const beat = songBeat - contentOrigin(context.clip);
  return context
    .currentAddedNotes()
    .some((note) => note.pitch === pitch && beat >= note.start && beat < note.start + note.length);
}

export interface ClickMemory {
  /** The last click, until the next press. */
  last: { press: GridPress; selectedBefore: ReadonlySet<string> } | null;
  /** The latest press of a finished double click, until a press elsewhere or later. */
  finished: GridPress | null;
}

/** True if a press follows another one so closely that both belong to one double click. */
function follows(press: GridPress, previous: GridPress): boolean {
  return (
    press.time - previous.time < DOUBLE_CLICK_MS &&
    Math.hypot(press.x - previous.x, press.y - previous.y) < DOUBLE_CLICK_PX
  );
}

function startTool(context: EditContext, press: GridPress): PointerGesture | null {
  if (press.noteId !== null) return startNoteDrag(context, press);
  return context.mode === "draw" ? startDraw(context, press) : startBoxSelect(context, press);
}

/** A press right after a double click: a click does nothing, a drag works as always. */
function startDragOnly(press: GridPress): PointerGesture {
  const isDrag = dragDetector(press);
  let tool: PointerGesture | null = null;
  let started = false;
  return {
    get kind() {
      return tool?.kind ?? "select";
    },
    move(now, point) {
      if (!isDrag(point)) return;
      if (!started) tool = startTool(now, press);
      started = true;
      tool?.move(now, point);
    },
    end(now, commit) {
      tool?.end(now, commit);
    },
  };
}

export function startGridTool(
  context: EditContext,
  press: GridPress,
  clicks: ClickMemory,
): PointerGesture | null {
  const { last, finished } = clicks;
  clicks.last = null;
  clicks.finished = null;
  const isSecond = last !== null && follows(press, last.press);
  const isFurther = finished !== null && follows(press, finished) && !press.additive;
  if (isFurther) clicks.finished = press;
  // Such a note cannot be edited yet, and a press on it is not one on empty space: quick clicks would add more
  // notes on top of it.
  if (press.noteId === null && isOnAddedNote(context, press)) {
    if (isSecond) clicks.finished = press;
    return null;
  }
  if (isFurther) return startDragOnly(press);
  const isDouble = isSecond && press.noteId === last.press.noteId && !press.additive;
  // The first click has added a note. It is not here when it is shorter than the grid cell.
  if (isDouble && press.noteId === null && context.mode === "draw") {
    clicks.finished = press;
    return null;
  }

  const selectedBefore = context.selected;
  const tool = startTool(context, press);
  // With Shift or Ctrl every click counts for the selection. A second click on something else (the note that
  // the first one added) starts no new double click, so a triple click does not delete the note.
  if (tool === null || press.additive) return tool;
  if (isSecond && !isDouble) {
    clicks.finished = press;
    return tool;
  }

  const isDrag = dragDetector(press);
  let dragged = false;
  return {
    get kind() {
      return tool.kind;
    },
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
        clicks.finished = press;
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
