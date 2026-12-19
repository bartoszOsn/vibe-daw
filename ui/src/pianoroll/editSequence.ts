// One increasing counter shared by the piano roll's notes.list requests and its edit commands (T-031). A sent
// edit stays in the local preview until a notes.list reply arrives whose request was sent after the edit's
// command completed: the engine answers a command before broadcasting project.changed, so such a reply always
// contains the edit (see useNoteEditing).
let last = 0;

/** The next value of the counter (strictly greater than every value returned before). */
export function nextEditSequence(): number {
  last += 1;
  return last;
}
