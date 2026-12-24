// Draw mode: a click on empty space adds a note of the grid length in the clicked grid cell, and sounds it.
import { roundBeats, snapFloor } from "../noteEditing";
import { DEFAULT_VELOCITY } from "../notePreview";
import { type EditContext, type GridPress, type PointerGesture, beatPitchAt } from "./gesture";

export function startDraw(context: EditContext, press: GridPress): PointerGesture | null {
  const { clip, snapStep, commands } = context;
  const [songBeat, pitch] = beatPitchAt(context, press);
  if (songBeat < clip.start) return null;
  const start = Math.max(0, roundBeats(snapFloor(songBeat, snapStep) - clip.start));
  if (start >= clip.length) return null;
  commands.addNotes([{ pitch, start, length: snapStep, velocity: DEFAULT_VELOCITY }], "add the note");
  context.preview?.strike(pitch, DEFAULT_VELOCITY);
  return null;
}
