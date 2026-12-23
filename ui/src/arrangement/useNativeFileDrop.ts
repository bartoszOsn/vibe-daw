// Files dropped on the desktop app's window (T-035): the desktop bridge (window.vibeNative.onFilesDropped)
// reports the absolute paths; audio files dropped on an audio track are imported with clip.importAudio, one
// after another after the track's last clip (like "Import audio…"). Each import is one command and one undo
// step; the clips arrive through project.changed like any change. Nothing happens in a plain browser.
//
// Where the drop landed: the bridge passes the position when the shell knows it. When the WebView itself took
// the drop (it then tries to open the file, which the app refuses and reports as a drop without a position),
// the position of the last `dragover` event in the page is used.
import type { Project } from "@vibe-daw/schema";
import { useEffect, useRef } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { isAudioFilePath } from "../files/filePicker";
import { getVibeNative, type NativeFileDrop } from "../shell/vibeNative";
import { startAfterLastClip } from "./useAudioImport";

/** A `dragover` older than this is not taken as the drop position. */
const DRAG_POSITION_MAX_AGE_MS = 5000;

interface Point {
  x: number;
  y: number;
}

function fileName(path: string): string {
  return path.split(/[\\/]/).pop() ?? path;
}

/** The track whose row (header or lane) is at `point`, if any. */
function trackIdAt(point: Point | null): string | null {
  if (point === null) return null;
  const row = document.elementFromPoint(point.x, point.y)?.closest<HTMLElement>("li[data-track-id]");
  return row?.dataset["trackId"] ?? null;
}

export function useNativeFileDrop({
  client,
  project,
  canEdit,
  onError,
}: {
  client: EngineClient;
  project: Project | null;
  canEdit: boolean;
  /** Reports a failed or refused drop (null clears the last error). */
  onError: (message: string | null) => void;
}): void {
  const latest = useRef({ client, project, canEdit, onError });
  useEffect(() => {
    latest.current = { client, project, canEdit, onError };
  });

  useEffect(() => {
    const bridge = getVibeNative();
    if (bridge === null) return;

    let lastDragOver: (Point & { time: number }) | null = null;
    const onDragOver = (event: DragEvent): void => {
      lastDragOver = { x: event.clientX, y: event.clientY, time: performance.now() };
    };

    const importDropped = async (drop: NativeFileDrop): Promise<void> => {
      const dragged = lastDragOver;
      lastDragOver = null;
      const point: Point | null =
        drop.x !== undefined && drop.y !== undefined
          ? { x: drop.x, y: drop.y }
          : dragged !== null && performance.now() - dragged.time <= DRAG_POSITION_MAX_AGE_MS
            ? dragged
            : null;

      const { client: engine, project: current, canEdit: editable, onError: report } = latest.current;
      if (!editable || current === null) {
        report("Could not import audio: no project is open");
        return;
      }
      const trackId = trackIdAt(point);
      const track = current.tracks.find((candidate) => candidate.id === trackId);
      if (track?.kind !== "audio") {
        report("Could not import audio: drop audio files on an audio track");
        return;
      }

      const audioPaths = drop.paths.filter(isAudioFilePath);
      const skipped = drop.paths.filter((path) => !isAudioFilePath(path));
      report(null);
      let start = startAfterLastClip(track);
      for (const filePath of audioPaths) {
        try {
          const { clip } = await engine.call("clip.importAudio", { trackId: track.id, filePath, start });
          start = clip.start + clip.length;
        } catch (reason: unknown) {
          report(
            `Could not import ${fileName(filePath)}: ${reason instanceof Error ? reason.message : String(reason)}`,
          );
          return;
        }
      }
      if (skipped.length > 0) {
        report(`Not an audio file (WAV, AIFF or FLAC): ${skipped.map(fileName).join(", ")}`);
      }
    };

    window.addEventListener("dragover", onDragOver, true);
    const unsubscribe = bridge.onFilesDropped((drop) => void importDropped(drop));
    return () => {
      window.removeEventListener("dragover", onDragOver, true);
      unsubscribe();
    };
  }, []);
}
