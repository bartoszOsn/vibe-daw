// The clip a take in progress becomes (T-075): drawn in the track's lane from transport.recordingProgress,
// growing with the playhead. Audio takes show a plain recording region (no peaks exist before the file is
// finished), MIDI takes the notes recorded so far (held notes grow). When the take ends the region
// disappears and the finished clip arrives with project.changed.
import type { RecordedNote } from "@vibe-daw/schema";
import { type CSSProperties, memo, useMemo } from "react";
import { NotePreview, type PreviewNote } from "../arrangement/ClipView";
import { useRecordingTake } from "./recordingStore";
import { useTrackRecordingContext } from "./useTrackRecording";

function previewNotes(notes: readonly RecordedNote[]): PreviewNote[] {
  return notes.map((note) => ({ pitch: note.pitch, start: note.start, length: note.length, muted: false }));
}

export const RecordingClip = memo(function RecordingClip({
  trackId,
  pixelsPerBeat,
}: {
  trackId: string;
  pixelsPerBeat: number;
}) {
  const recording = useTrackRecordingContext();
  const take = useRecordingTake(recording?.progress ?? null, trackId);
  const notes = useMemo(() => (take?.notes === undefined ? null : previewNotes(take.notes)), [take]);
  if (take === null) return null;
  const length = Math.max(0, take.end - take.start);
  const style = {
    left: `${String(take.start * pixelsPerBeat)}px`,
    width: `${String(length * pixelsPerBeat)}px`,
  } as CSSProperties;
  const kind = notes === null ? "audio" : "midi";
  return (
    <div
      className="clip clip-recording"
      role="img"
      aria-label={`Recording (${kind})`}
      title="Recording…"
      style={style}
      data-testid="recording-clip"
      data-recording-kind={kind}
      data-start={take.start}
      data-length={length}
    >
      <div className="clip-title">Recording…</div>
      <div className="clip-body">
        {notes === null || length <= 0 ? null : <NotePreview notes={notes} length={length} />}
      </div>
    </div>
  );
});
