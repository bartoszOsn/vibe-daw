import { useEffect, useMemo } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { NotePreview } from "./notePreview";

/**
 * Plays notes on the instrument of `trackId`; null while `enabled` is false. A held note ends when the switch
 * is turned off, the clip moves to another track, or the piano roll closes or shows another clip.
 */
export function useNotePreview(client: EngineClient, trackId: string, enabled: boolean): NotePreview | null {
  const preview = useMemo(
    () => (enabled ? new NotePreview(client, trackId) : null),
    [client, trackId, enabled],
  );
  useEffect(() => () => preview?.stop(), [preview]);
  return preview;
}
