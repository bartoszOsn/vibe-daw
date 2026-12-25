// The length of the note drawn or resized last (T-172): the next clicked note gets it. One value for the whole
// note editor, so it also applies to the next clip that is opened; it is forgotten when the app is closed and when
// another grid is chosen (T-173).
let last: number | null = null;

/** Length in beats, or null until a note was drawn with a drag or resized. */
export function lastNoteLength(): number | null {
  return last;
}

export function rememberNoteLength(beats: number): void {
  last = beats;
}

/** The next clicked note is one grid step long again. */
export function forgetNoteLength(): void {
  last = null;
}
