// Notes of the clip open in the piano roll, from notes.list. Fetched again whenever the clip's notesHash
// changes in a project.changed snapshot (the same trigger as the arrangement's note previews, ADR-041).
// Every received snapshot counts, not only the drawn ones: of an edit and its quick undo React may draw only
// the last snapshot, with the same hash as before the edit. Without a new notes.list the edit would stay on
// the screen as pending (usePendingNotes.ts).
//
// Until the new notes arrive the previous ones stay visible, so an edit does not flicker. If loading fails
// (after one automatic retry) the error is reported so the view can show it and offer a manual retry.
import type { Clip, Note, Project } from "@vibe-daw/schema";
import { useCallback, useEffect, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import { nextEditSequence } from "./editSequence";

interface Loaded {
  clipId: string;
  notes: readonly Note[] | null;
  error: string | null;
  /** Edit sequence number taken when the request for `notes` was sent (0 without notes). */
  requestedAt: number;
}

export interface OpenClipNotes {
  /** The clip's notes, or null until the first notes.list reply for this clip arrived. */
  notes: readonly Note[] | null;
  /** Message of the last failed notes.list for this clip, or null; cleared by the next successful reply. */
  error: string | null;
  /** Edit sequence number (editSequence.ts) taken when the request for `notes` was sent; 0 without notes. */
  requestedAt: number;
  /** Requests the notes again (after an error). */
  retry: () => void;
}

function notesHashOf(project: Project, clipId: string): string | undefined {
  for (const track of project.tracks) {
    for (const clip of track.clips) if (clip.id === clipId) return clip.notesHash;
  }
  return undefined;
}

/** Notes hash of the latest received snapshot, and how often it has changed. */
interface SeenHash {
  clipId: string | null;
  hash: string | undefined;
  changes: number;
}

/** Counts the changes of the clip's notesHash in the project.changed notifications, also those never drawn. */
function useNotesChanges(client: EngineClient, clipId: string | null, hash: string | undefined): number {
  const [seen, setSeen] = useState<SeenHash>({ clipId, hash, changes: 0 });
  if (seen.clipId !== clipId) setSeen({ clipId, hash, changes: 0 });

  useEffect(() => {
    if (clipId === null) return;
    return client.onNotification("project.changed", ({ project }) => {
      if (project === undefined) return;
      const next = notesHashOf(project, clipId);
      setSeen((last) =>
        last.clipId !== clipId || last.hash === next
          ? last
          : { clipId, hash: next, changes: last.changes + 1 },
      );
    });
  }, [client, clipId]);

  return seen.changes;
}

export function useOpenClipNotes(
  client: EngineClient,
  status: ConnectionStatus,
  clip: Clip | null,
): OpenClipNotes {
  const [loaded, setLoaded] = useState<Loaded | null>(null);
  const [attempt, setAttempt] = useState(0);
  const clipId = clip?.kind === "midi" ? clip.id : null;
  const hash = clip?.notesHash;
  const changes = useNotesChanges(client, clipId, hash);

  useEffect(() => {
    if (clipId === null || status !== "open") return;
    let active = true;
    const request = () => {
      const requestedAt = nextEditSequence();
      return client.call("notes.list", { clipId }).then(({ notes }) => ({ notes, requestedAt }));
    };
    request()
      // One retry covers a transient failure; after that the error is shown with a retry button.
      .catch(request)
      .then(
        ({ notes, requestedAt }) => {
          if (active) setLoaded({ clipId, notes, error: null, requestedAt });
        },
        (reason: unknown) => {
          if (!active) return;
          const message = reason instanceof Error ? reason.message : String(reason);
          // Notes shown before stay visible; the error is reported alongside them.
          setLoaded((previous) =>
            previous !== null && previous.clipId === clipId && previous.notes !== null
              ? { ...previous, error: message }
              : { clipId, notes: null, error: message, requestedAt: 0 },
          );
        },
      );
    return () => {
      active = false;
    };
  }, [client, status, clipId, hash, changes, attempt]);

  const retry = useCallback(() => setAttempt((value) => value + 1), []);
  const current = loaded !== null && loaded.clipId === clipId ? loaded : null;
  return {
    notes: current?.notes ?? null,
    error: current?.error ?? null,
    requestedAt: current?.requestedAt ?? 0,
    retry,
  };
}
