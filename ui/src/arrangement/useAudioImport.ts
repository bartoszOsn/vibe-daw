// "Import audio…" on an audio track (T-033): asks the AudioFilePicker for a file and sends clip.importAudio
// (one undo step). The clip goes right after the last clip on the track (at the song start on an empty
// track), so it never overlaps an existing clip. The new clip arrives through project.changed like any change.
import type { Project } from "@vibe-daw/schema";
import { useCallback, useEffect, useRef } from "react";
import type { EngineClient } from "../engine/rpcClient";
import type { AudioFilePicker } from "../files/filePicker";

/** Where an imported clip goes: right after the last clip on the track (at the song start on an empty track). */
export function startAfterLastClip(track: Project["tracks"][number]): number {
  return Math.max(0, ...track.clips.map((clip) => clip.start + clip.length));
}

export function useAudioImport({
  client,
  project,
  canEdit,
  picker,
  onError,
}: {
  client: EngineClient;
  project: Project | null;
  canEdit: boolean;
  picker: AudioFilePicker;
  /** Reports a failed import (null clears the last error). */
  onError: (message: string | null) => void;
}): (trackId: string) => void {
  const latest = useRef({ client, project, canEdit, picker, onError });
  useEffect(() => {
    latest.current = { client, project, canEdit, picker, onError };
  });

  return useCallback((trackId: string): void => {
    if (!latest.current.canEdit) return;
    void (async () => {
      const filePath = await latest.current.picker.pickAudioFile();
      if (filePath === null) return;
      // Read the track after the dialog: an agent may have changed it in the meantime.
      const { client: engine, project: current, onError: report } = latest.current;
      const track = current?.tracks.find((candidate) => candidate.id === trackId);
      if (track === undefined) {
        report("Could not import audio: the track no longer exists");
        return;
      }
      const start = startAfterLastClip(track);
      report(null);
      try {
        await engine.call("clip.importAudio", { trackId, filePath, start });
      } catch (reason: unknown) {
        report(`Could not import audio: ${reason instanceof Error ? reason.message : String(reason)}`);
      }
    })();
  }, []);
}
