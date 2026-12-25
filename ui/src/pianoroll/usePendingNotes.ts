// Edits still in flight (T-031). Added notes (T-172) are kept the same way, but separately (`addedNotes`): they
// have no id until the engine answers, so they are only shown and cannot be edited yet.
// Sent notes.update and notes.remove edits stay in a pending list and are re-applied on top of
// every notes.list reply until a reply arrives whose request was sent after the edit's command completed
// (editSequence.ts); only then does the engine's state contain the edit for sure. So consecutive edits (fast
// arrow keys, a drag right after a key press) always start from the confirmed notes plus the edits still in
// flight, and the notes never jump back. A failed command drops its pending edit.
import type { Note, NoteInput, NoteUpdate } from "@vibe-daw/schema";
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import { nextEditSequence } from "./editSequence";
import { applyUpdates } from "./noteEditing";

/** What a sent notes.update, notes.add or notes.remove changes. */
interface NoteChange {
  updates?: readonly NoteUpdate[];
  added?: readonly NoteInput[];
  removed?: ReadonlySet<string>;
}

/** A sent command that the shown notes may not contain yet. */
interface PendingEdit extends NoteChange {
  key: number;
  /** Edit sequence number taken when the command completed; null while it is in flight. */
  resolvedAt: number | null;
}

const NO_EDITS: readonly PendingEdit[] = [];

/** Pending edits that a notes.list reply requested at `requestedAt` may not contain yet. */
function unconfirmed(edits: readonly PendingEdit[], requestedAt: number): readonly PendingEdit[] {
  const live = edits.filter((edit) => edit.resolvedAt === null || edit.resolvedAt >= requestedAt);
  return live.length === edits.length ? edits : live;
}

/** The engine's notes with the unconfirmed pending edits applied in the order they were sent. */
function withPending(
  notes: readonly Note[],
  edits: readonly PendingEdit[],
  requestedAt: number,
): readonly Note[] {
  let result = notes;
  for (const edit of unconfirmed(edits, requestedAt)) {
    const { updates, removed } = edit;
    if (updates !== undefined) result = applyUpdates(result, updates);
    if (removed !== undefined) result = result.filter((note) => !removed.has(note.id));
  }
  return result;
}

/** The sent new notes that a notes.list reply requested at `requestedAt` may not contain yet. */
function addedIn(edits: readonly PendingEdit[], requestedAt: number): readonly NoteInput[] {
  return unconfirmed(edits, requestedAt).flatMap((edit) => edit.added ?? []);
}

export interface PendingNotes {
  /** The engine's notes with the pending edits applied, for rendering. */
  baseNotes: readonly Note[];
  /** Sent new notes that the engine's notes do not contain yet, for rendering. */
  addedNotes: readonly NoteInput[];
  /** The same at this moment, also between an edit and the next render: what the next edit starts from. */
  currentNotes: () => readonly Note[];
  /** `addedNotes` at this moment, also between an edit and the next render. */
  currentAddedNotes: () => readonly NoteInput[];
  /** Shows a change until the engine's notes contain it; `sent` is its command. */
  addPending: (change: NoteChange, sent: Promise<unknown>) => void;
}

/** `notesRequestedAt`: edit sequence number taken when the request for `engineNotes` was sent. */
export function usePendingNotes(engineNotes: readonly Note[], notesRequestedAt: number): PendingNotes {
  const [pending, setPendingState] = useState<readonly PendingEdit[]>(NO_EDITS);
  // Source of truth for the pending edits, also between a key press and the next render.
  const pendingRef = useRef<readonly PendingEdit[]>(NO_EDITS);
  const editKey = useRef(0);

  const updatePending = useCallback((change: (edits: readonly PendingEdit[]) => readonly PendingEdit[]) => {
    const next = change(pendingRef.current);
    if (next === pendingRef.current) return;
    pendingRef.current = next;
    setPendingState(next);
  }, []);

  // Edits contained in the latest notes.list reply leave the pending list.
  useEffect(() => {
    updatePending((edits) => unconfirmed(edits, notesRequestedAt));
  }, [notesRequestedAt, updatePending]);

  const baseNotes = useMemo(
    () => withPending(engineNotes, pending, notesRequestedAt),
    [engineNotes, pending, notesRequestedAt],
  );

  const addedNotes = useMemo(() => addedIn(pending, notesRequestedAt), [pending, notesRequestedAt]);

  const latest = useRef({ engineNotes, notesRequestedAt });
  useLayoutEffect(() => {
    latest.current = { engineNotes, notesRequestedAt };
  }, [engineNotes, notesRequestedAt]);
  const currentNotes = useCallback(
    (): readonly Note[] =>
      withPending(latest.current.engineNotes, pendingRef.current, latest.current.notesRequestedAt),
    [],
  );

  const currentAddedNotes = useCallback(
    (): readonly NoteInput[] => addedIn(pendingRef.current, latest.current.notesRequestedAt),
    [],
  );

  const addPending = useCallback(
    (change: NoteChange, sent: Promise<unknown>) => {
      editKey.current += 1;
      const key = editKey.current;
      updatePending((edits) => [...edits, { ...change, key, resolvedAt: null }]);
      sent.then(
        () => {
          const resolvedAt = nextEditSequence();
          updatePending((edits) => edits.map((edit) => (edit.key === key ? { ...edit, resolvedAt } : edit)));
        },
        () => updatePending((edits) => edits.filter((edit) => edit.key !== key)),
      );
    },
    [updatePending],
  );

  return { baseNotes, addedNotes, currentNotes, currentAddedNotes, addPending };
}
