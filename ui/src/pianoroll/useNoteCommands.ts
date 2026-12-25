// The notes.* commands of the note editor. Every call is one command, so exactly one undo step (ADR-032).
import type { Clip, Note, NoteInput, NoteUpdate } from "@vibe-daw/schema";
import { type Dispatch, type RefObject, type SetStateAction, useMemo } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { clampMove, moveUpdates } from "./noteEditing";
import { notesRange } from "./noteRange";
import type { NotePreview } from "./notePreview";
import type { PendingNotes } from "./usePendingNotes";

/**
 * The notes added last, while they are still on their way into the selection; null after the user has selected
 * something else. They may have arrived already (see currentAddedNotes).
 */
export type ArrivingNotes = readonly NoteInput[] | null;

export interface NoteCommands {
  /**
   * Adds notes and selects them, unless the user selects something else before the engine answers; they are shown at
   * once. `what` completes "Could not ..." in the error message. Resolves to the new ids, none if it failed.
   */
  addNotes: (notes: NoteInput[], what: string) => Promise<readonly string[]>;
  /** Changes notes; the change is shown at once. Sends nothing for an empty list. */
  updateNotes: (updates: NoteUpdate[], what: string) => void;
  /** Removes notes; they disappear at once. */
  removeNotes: (ids: string[], what: string) => void;
  removeSelected: () => void;
  /** Moves the selected notes, limited to the range of the notes and the pitch range. A new pitch sounds (one note only). */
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
  clip,
  snapStep,
  selectedRef,
  arrivingRef,
  setSelected,
  currentNotes,
  addPending,
  preview,
  onError,
}: {
  client: EngineClient;
  clip: Clip;
  snapStep: number;
  /** The selection of the latest render. */
  selectedRef: RefObject<ReadonlySet<string>>;
  /** Gets the added notes, which are selected as soon as the engine has them (ArrivingNotes). */
  arrivingRef: RefObject<ArrivingNotes>;
  setSelected: Dispatch<SetStateAction<ReadonlySet<string>>>;
  currentNotes: () => readonly Note[];
  addPending: PendingNotes["addPending"];
  preview: NotePreview | null;
  onError: (message: string) => void;
}): NoteCommands {
  return useMemo(() => {
    const { id: clipId } = clip;
    const fail = (what: string) => (reason: unknown) => onError(`Could not ${what}: ${errorText(reason)}`);
    const updateNotes = (updates: NoteUpdate[], what: string): void => {
      if (updates.length === 0) return;
      const sent = client.call("notes.update", { clipId, notes: updates });
      addPending({ updates }, sent);
      sent.catch(fail(what));
    };
    const removeNotes = (ids: string[], what: string): void => {
      if (ids.length === 0) return;
      const sent = client.call("notes.remove", { clipId, noteIds: ids });
      addPending({ removed: new Set(ids) }, sent);
      sent.catch(fail(what));
    };
    return {
      updateNotes,
      addNotes(notes, what) {
        const sent = client.call("notes.add", { clipId, notes });
        addPending({ added: notes }, sent);
        arrivingRef.current = notes;
        return sent.then(
          ({ noteIds }) => {
            // What the user has selected, or added, since then counts.
            if (arrivingRef.current === notes) setSelected(new Set(noteIds));
            return noteIds;
          },
          (reason: unknown) => {
            fail(what)(reason);
            if (arrivingRef.current === notes) arrivingRef.current = null;
            return [];
          },
        );
      },
      removeNotes,
      removeSelected() {
        const ids = selectedRef.current;
        const targets = currentNotes().filter((note) => ids.has(note.id));
        removeNotes(
          targets.map((note) => note.id),
          "delete the notes",
        );
      },
      moveSelected(beats, semitones) {
        const ids = selectedRef.current;
        const targets = currentNotes().filter((note) => ids.has(note.id));
        const delta = clampMove(targets, { beats, semitones }, notesRange(clip), snapStep);
        updateNotes(moveUpdates(targets, delta, clip), "move the notes");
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
    clip,
    snapStep,
    selectedRef,
    arrivingRef,
    setSelected,
    currentNotes,
    addPending,
    preview,
    onError,
  ]);
}
