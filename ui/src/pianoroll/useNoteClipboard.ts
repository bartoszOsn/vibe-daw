// Copy, cut, paste and duplicate in the note editor (T-173). Every action is one command, so one undo step, and the
// new notes are selected afterwards.
//
// Ctrl+V pastes where the user clicked on empty space, or at the playhead when somebody set that after the click.
// After a paste the place moves behind the pasted notes, so the next Ctrl+V continues there; when the pasted notes are
// gone again (undo), the place before the paste counts.
import type { Clip, Note, NoteInput } from "@vibe-daw/schema";
import {
  type Dispatch,
  type RefObject,
  type SetStateAction,
  useCallback,
  useEffect,
  useMemo,
  useState,
} from "react";
import type { EngineClient } from "../engine/rpcClient";
import type { TransportStore } from "../transport/transportStore";
import { nextEditSequence } from "./editSequence";
import {
  copiedNotes,
  copyNotes,
  pasteBeatAtPlayhead,
  placeCopies,
  rememberCopiedNotes,
  repeatDistance,
  spanOf,
} from "./noteClipboard";
import { copyOfNote, isSameNote } from "./noteEditing";
import { BEAT_TOLERANCE, notesRange } from "./noteRange";
import type { ArrivingNotes, NoteCommands } from "./useNoteCommands";

export interface NoteClipboard {
  /** These do nothing without selected (paste: copied) notes. */
  copy: () => void;
  cut: () => void;
  paste: () => void;
  /** Adds a copy of the selected notes right after them. */
  duplicate: () => void;
  /** Adds new notes, except where the same note already is. `verb` completes "Could not ... the notes". */
  addCopies: (notes: readonly NoteInput[], verb: string) => Promise<readonly string[]> | null;
  /** Sets where the next paste goes, in content beats. */
  setPasteBeat: (beat: number) => void;
}

/** Where Ctrl+V pastes. */
interface PastePlace {
  /** Content beats. */
  beat: number;
  /** The paste that moved the place here, or null after a click. */
  paste: {
    /** The sent command; tells which paste this is. */
    sent: Promise<readonly string[]>;
    /** The pasted notes; null until the engine has answered. */
    ids: readonly string[] | null;
    /** Edit sequence number of the answer. */
    answeredAt: number;
    /** The place before it; null = the playhead. */
    before: PastePlace | null;
  } | null;
}

/** The place that counts now: without the pastes whose notes are all gone again. */
function currentPlace(
  place: PastePlace | null,
  engineNotes: readonly Note[],
  notesRequestedAt: number,
): PastePlace | null {
  let current = place;
  while (current !== null && current.paste !== null) {
    const { ids, answeredAt, before } = current.paste;
    if (ids === null) break;
    // Notes read before the answer may not contain the pasted ones yet. A failed paste has none.
    if (ids.length > 0 && answeredAt >= notesRequestedAt) break;
    if (engineNotes.some((note) => ids.includes(note.id))) break;
    current = before;
  }
  return current;
}

export function useNoteClipboard({
  client,
  clip,
  engineNotes,
  notesRequestedAt,
  snapStep,
  transport,
  selectedRef,
  arrivingRef,
  setSelected,
  currentNotes,
  currentAddedNotes,
  commands,
  setNotice,
}: {
  client: EngineClient;
  clip: Clip;
  engineNotes: readonly Note[];
  notesRequestedAt: number;
  snapStep: number;
  transport: TransportStore;
  /** The selection of the latest render. */
  selectedRef: RefObject<ReadonlySet<string>>;
  arrivingRef: RefObject<ArrivingNotes>;
  setSelected: Dispatch<SetStateAction<ReadonlySet<string>>>;
  currentNotes: () => readonly Note[];
  currentAddedNotes: () => readonly NoteInput[];
  commands: NoteCommands;
  /** Tells the user what an action could not do. */
  setNotice: (text: string) => void;
}): { clipboard: NoteClipboard; pasteBeat: number | null } {
  const [lastPlace, setPlace] = useState<PastePlace | null>(null);
  const place = useMemo(() => {
    const current = currentPlace(lastPlace, engineNotes, notesRequestedAt);
    if (current === null || clip.loop === undefined) return current;
    // The loop can have been changed since the click.
    const { start, end } = notesRange(clip);
    return current.beat >= start && current.beat < end - BEAT_TOLERANCE ? current : null;
  }, [lastPlace, engineNotes, notesRequestedAt, clip]);

  // When somebody sets the playhead, the clicked place no longer counts. The commands tell this apart from a playhead
  // that moves because it plays; stopping only takes it back to where playing began. Stop while stopped sets it to
  // the song start.
  useEffect(() => {
    let playing = false;
    const follow = (): void => {
      playing = transport.getSnapshot()?.playing ?? false;
    };
    follow();
    const offTransport = transport.subscribe(follow);
    const offChanged = client.onNotification("project.changed", ({ cause }) => {
      if (cause === "transport.play" || cause === "transport.record") {
        playing = true;
      } else if (cause === "transport.setPosition") {
        setPlace(null);
      } else if (cause === "transport.stop") {
        if (!playing && (transport.getSnapshot()?.position ?? 0) > 0) setPlace(null);
        playing = false;
      }
    });
    return () => {
      offTransport();
      offChanged();
    };
  }, [client, transport]);

  const setPasteBeat = useCallback((beat: number) => setPlace({ beat, paste: null }), []);

  const clipboard = useMemo((): NoteClipboard => {
    const selectedNotes = (): Note[] => {
      const ids = selectedRef.current;
      return currentNotes().filter((note) => ids.has(note.id));
    };
    const addCopies: NoteClipboard["addCopies"] = (notes, verb) => {
      const present = [...currentNotes(), ...currentAddedNotes()];
      const added = notes.filter((note) => !present.some((other) => isSameNote(other, note)));
      if (added.length === 0) {
        setNotice("Nothing added: the same notes are already there");
        return null;
      }
      // Until the engine has answered, the next key must not act on the old selection.
      setSelected(new Set());
      return commands.addNotes(added, `${verb} the notes`);
    };
    /** addCopies for notes that may lie after the clip end; those are left out. */
    const addInside = (notes: readonly NoteInput[], beats: number, verb: string) => {
      const { placed, leftOut } = placeCopies(notes, beats, clip);
      const { start } = notesRange(clip);
      if (notes.some((note) => note.start + beats < start - BEAT_TOLERANCE)) {
        // Copies of notes before the loop.
        setNotice(`${String(leftOut)} of ${String(notes.length)} notes left out: outside the loop`);
        return placed.length === 0 ? null : addCopies(placed, verb);
      }
      if (placed.length === 0) {
        setNotice(`Nothing added: no room before the ${clip.loop === undefined ? "clip" : "loop"} end`);
        return null;
      }
      const sent = addCopies(placed, verb);
      if (sent !== null && leftOut > 0) {
        setNotice(
          `${String(leftOut)} of ${String(notes.length)} notes left out: after the ${clip.loop === undefined ? "clip" : "loop"} end`,
        );
      }
      return sent;
    };
    const copy = (): Note[] => {
      const notes = selectedNotes();
      const content = copyNotes(notes);
      if (content !== null) rememberCopiedNotes(content);
      return notes;
    };
    return {
      copy() {
        copy();
      },
      cut() {
        commands.removeNotes(
          copy().map((note) => note.id),
          "cut the notes",
        );
      },
      paste() {
        const content = copiedNotes();
        if (content === null) return;
        const beat =
          place?.beat ?? pasteBeatAtPlayhead(clip, transport.getSnapshot()?.position ?? null, snapStep);
        const sent = addInside(content.notes, beat, "paste");
        if (sent === null) return;
        const next = beat + repeatDistance(content.span, snapStep);
        // Without room for another copy the place stays, so the next paste says that the notes are there.
        if (next >= notesRange(clip).end - BEAT_TOLERANCE) return;
        const paste: NonNullable<PastePlace["paste"]> = { sent, ids: null, answeredAt: 0, before: place };
        setPlace({ beat: next, paste });
        void sent.then((ids) => {
          const answeredAt = nextEditSequence();
          const replace = (current: PastePlace | null): PastePlace | null => {
            if (current === null || current.paste === null) return current;
            if (current.paste.sent === sent) {
              return { ...current, paste: { ...current.paste, ids, answeredAt } };
            }
            return { ...current, paste: { ...current.paste, before: replace(current.paste.before) } };
          };
          setPlace(replace);
        });
      },
      duplicate() {
        // Notes that were just added and are not selected yet are copied too, so quick presses all count.
        const added = currentAddedNotes();
        const arriving = arrivingRef.current?.filter((note) => added.includes(note)) ?? [];
        const notes = arriving.length > 0 ? arriving : selectedNotes().map(copyOfNote);
        if (notes.length === 0) return;
        addInside(notes, repeatDistance(spanOf(notes), snapStep), "duplicate");
      },
      addCopies,
      setPasteBeat,
    };
  }, [
    clip,
    place,
    snapStep,
    transport,
    selectedRef,
    arrivingRef,
    setSelected,
    currentNotes,
    currentAddedNotes,
    commands,
    setNotice,
    setPasteBeat,
  ]);

  return { clipboard, pasteBeat: place?.beat ?? null };
}
