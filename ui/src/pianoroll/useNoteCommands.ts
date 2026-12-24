// The notes.* commands of the note editor. Every call is one command, so exactly one undo step (ADR-032).
import type { Note, NoteInput, NoteUpdate } from "@vibe-daw/schema";
import { type Dispatch, type RefObject, type SetStateAction, useMemo } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { clampMove, moveUpdates } from "./noteEditing";
import type { NotePreview } from "./notePreview";
import type { PendingNotes } from "./usePendingNotes";

export interface NoteCommands {
  /** Adds notes and selects them; they are shown at once. `what` completes "Could not ..." in the error message. */
  addNotes: (notes: NoteInput[], what: string) => void;
  /** Changes notes; the change is shown at once. Sends nothing for an empty list. */
  updateNotes: (updates: NoteUpdate[], what: string) => void;
  removeNotes: (ids: string[], what: string) => void;
  removeSelected: () => void;
  /** Moves the selected notes, limited to the clip and the pitch range. A new pitch sounds (one note only). */
  moveSelected: (beats: number, semitones: number) => void;
  /** Quantizes the selected notes, or all notes when nothing is selected, to the grid (as in Ableton). */
  quantize: () => void;
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

/** The note that is heard when several move together: the first one, of a chord the highest. */
function leadNote(notes: readonly Note[]): Note | null {
  return notes.reduce<Note | null>(
    (lead, note) =>
      lead === null || note.start < lead.start || (note.start === lead.start && note.pitch > lead.pitch)
        ? note
        : lead,
    null,
  );
}

export function useNoteCommands({
  client,
  clipId,
  clipLength,
  snapStep,
  selectedRef,
  setSelected,
  currentNotes,
  addPending,
  preview,
  onError,
}: {
  client: EngineClient;
  clipId: string;
  clipLength: number;
  snapStep: number;
  /** The selection of the latest render. */
  selectedRef: RefObject<ReadonlySet<string>>;
  setSelected: Dispatch<SetStateAction<ReadonlySet<string>>>;
  currentNotes: () => readonly Note[];
  addPending: PendingNotes["addPending"];
  preview: NotePreview | null;
  onError: (message: string) => void;
}): NoteCommands {
  return useMemo(() => {
    const fail = (what: string) => (reason: unknown) => onError(`Could not ${what}: ${errorText(reason)}`);
    const updateNotes = (updates: NoteUpdate[], what: string): void => {
      if (updates.length === 0) return;
      const sent = client.call("notes.update", { clipId, notes: updates });
      addPending({ updates }, sent);
      sent.catch(fail(what));
    };
    const removeNotes = (ids: string[], what: string): void => {
      if (ids.length === 0) return;
      client.call("notes.remove", { clipId, noteIds: ids }).catch(fail(what));
    };
    return {
      updateNotes,
      addNotes(notes, what) {
        const sent = client.call("notes.add", { clipId, notes });
        addPending({ added: notes }, sent);
        sent.then(({ noteIds }) => setSelected(new Set(noteIds)), fail(what));
      },
      removeNotes,
      removeSelected() {
        removeNotes([...selectedRef.current], "delete the notes");
      },
      moveSelected(beats, semitones) {
        const ids = selectedRef.current;
        const targets = currentNotes().filter((note) => ids.has(note.id));
        const delta = clampMove(targets, { beats, semitones }, clipLength, snapStep);
        updateNotes(moveUpdates(targets, delta), "move the notes");
        const lead = leadNote(targets);
        if (lead !== null && delta.semitones !== 0) {
          preview?.slide(lead.pitch + delta.semitones, lead.velocity);
        }
      },
      quantize() {
        const ids = [...selectedRef.current];
        const params = ids.length > 0 ? { clipId, grid: snapStep, noteIds: ids } : { clipId, grid: snapStep };
        client.call("notes.quantize", params).catch(fail("quantize the notes"));
      },
    };
  }, [
    client,
    clipId,
    clipLength,
    snapStep,
    selectedRef,
    setSelected,
    currentNotes,
    addPending,
    preview,
    onError,
  ]);
}
