// The length of the note drawn or resized last (T-172): the next clicked note gets it. One value for the whole
// note editor, so it also applies to the next clip that is opened; it is forgotten when the app is closed.
let last: number | null = null;

/** Length in beats, or null until a note was drawn with a drag or resized. */
export function lastNoteLength(): number | null {
  return last;
}

export function rememberNoteLength(beats: number): void {
  last = beats;
}
