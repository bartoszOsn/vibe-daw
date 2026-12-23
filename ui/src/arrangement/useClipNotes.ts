// Notes of the project's MIDI clips for the arrangement's note preview. Fetched with notes.list and
// cached per clip by notesHash (ADR-026): a clip is fetched again only when its hash changes. Until the
// new notes arrive the previous ones stay visible, so an edit does not make the preview flicker.
import type { Note, Project } from "@vibe-daw/schema";
import { useEffect, useRef, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";

export interface CachedNotes {
  /** notesHash the notes were requested for. */
  hash: string;
  notes: readonly Note[];
}

export type NotesByClip = ReadonlyMap<string, CachedNotes>;

function midiClipIds(project: Project | null): Set<string> {
  const ids = new Set<string>();
  for (const track of project?.tracks ?? []) {
    for (const clip of track.clips) if (clip.kind === "midi") ids.add(clip.id);
  }
  return ids;
}

export function useClipNotes(
  client: EngineClient,
  status: ConnectionStatus,
  project: Project | null,
): NotesByClip {
  const [cache, setCache] = useState<NotesByClip>(() => new Map());
  // Requests in flight, keyed by clip id and hash, so a re-render does not send the same request again.
  const inFlight = useRef(new Set<string>());
  // Latest committed project, so a late response prunes against the clips that exist now, not against
  // the ones that existed when the request was sent.
  const latestProject = useRef(project);

  useEffect(() => {
    latestProject.current = project;
    if (project === null || status !== "open") return;
    for (const track of project.tracks) {
      for (const clip of track.clips) {
        if (clip.kind !== "midi" || clip.notesHash === undefined) continue;
        const hash = clip.notesHash;
        if (cache.get(clip.id)?.hash === hash) continue;
        const key = `${clip.id}\n${hash}`;
        if (inFlight.current.has(key)) continue;
        inFlight.current.add(key);
        const request = () => client.call("notes.list", { clipId: clip.id });
        request()
          // One retry covers a transient failure (e.g. a timeout). If it fails again the clip was deleted
          // or the connection dropped: the next snapshot with a changed hash, or a reconnect, retries.
          .catch(request)
          .then(
            ({ notes }) => {
              // Entries of clips that no longer exist are dropped whenever new notes arrive.
              setCache((previous) => {
                const present = midiClipIds(latestProject.current);
                if (!present.has(clip.id)) return previous;
                const next = new Map([...previous].filter(([id]) => present.has(id)));
                return next.set(clip.id, { hash, notes });
              });
            },
            () => undefined,
          )
          .finally(() => inFlight.current.delete(key));
      }
    }
  }, [client, status, project, cache]);

  return cache;
}
