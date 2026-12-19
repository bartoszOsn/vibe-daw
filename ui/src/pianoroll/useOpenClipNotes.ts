// Notes of the clip open in the piano roll, from notes.list. Fetched again whenever the clip's notesHash
// changes in a project.changed snapshot (the same trigger as the arrangement's note previews, ADR-041);
// until the new notes arrive the previous ones stay visible, so an edit does not flicker. If loading fails
// (after one automatic retry) the error is reported so the view can show it and offer a manual retry.
import type { Clip, Note } from "@vibe-daw/schema";
import { useCallback, useEffect, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";

interface Loaded {
  clipId: string;
  notes: readonly Note[] | null;
  error: string | null;
}

export interface OpenClipNotes {
  /** The clip's notes, or null until the first notes.list reply for this clip arrived. */
  notes: readonly Note[] | null;
  /** Message of the last failed notes.list for this clip, or null; cleared by the next successful reply. */
  error: string | null;
  /** Requests the notes again (after an error). */
  retry: () => void;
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

  useEffect(() => {
    if (clipId === null || status !== "open") return;
    let active = true;
    const request = () => client.call("notes.list", { clipId });
    request()
      // One retry covers a transient failure; after that the error is shown with a retry button.
      .catch(request)
      .then(
        ({ notes }) => {
          if (active) setLoaded({ clipId, notes, error: null });
        },
        (reason: unknown) => {
          if (!active) return;
          const message = reason instanceof Error ? reason.message : String(reason);
          // Notes shown before stay visible; the error is reported alongside them.
          setLoaded((previous) =>
            previous !== null && previous.clipId === clipId && previous.notes !== null
              ? { ...previous, error: message }
              : { clipId, notes: null, error: message },
          );
        },
      );
    return () => {
      active = false;
    };
  }, [client, status, clipId, hash, attempt]);

  const retry = useCallback(() => setAttempt((value) => value + 1), []);
  const current = loaded !== null && loaded.clipId === clipId ? loaded : null;
  return { notes: current?.notes ?? null, error: current?.error ?? null, retry };
}
