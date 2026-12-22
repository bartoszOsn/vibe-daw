import type { Clip, Note } from "@vibe-daw/schema";
import { type CSSProperties, memo, useContext } from "react";
import { AudioClipBody } from "./AudioClipBody";
import type { ClipPeaks } from "./useClipPeaks";
import { ClipEditingContext } from "./useClipEditing";

/** Smallest pitch range shown in a note preview, so a few notes do not fill the whole clip height. */
const MIN_PREVIEW_PITCHES = 12;

/** What a note preview needs of a note (also notes of a take in progress, T-075). */
export type PreviewNote = Pick<Note, "pitch" | "start" | "length" | "muted">;

/** One SVG path for all notes: a rectangle per note in a beats x pitch coordinate system. */
function notesPath(notes: readonly PreviewNote[], topPitch: number): string {
  return notes
    .map(
      (note) =>
        `M${String(note.start)} ${String(topPitch - note.pitch)}h${String(note.length)}v1h${String(-note.length)}z`,
    )
    .join("");
}

export function NotePreview({ notes, length }: { notes: readonly PreviewNote[]; length: number }) {
  if (notes.length === 0) return null;
  let low = 127;
  let high = 0;
  for (const note of notes) {
    low = Math.min(low, note.pitch);
    high = Math.max(high, note.pitch);
  }
  let span = high - low + 1;
  if (span < MIN_PREVIEW_PITCHES) {
    low -= Math.floor((MIN_PREVIEW_PITCHES - span) / 2);
    span = MIN_PREVIEW_PITCHES;
  }
  const topPitch = low + span - 1;
  const playing = notes.filter((note) => !note.muted);
  const muted = notes.filter((note) => note.muted);
  return (
    <svg
      className="clip-notes"
      viewBox={`0 0 ${String(length)} ${String(span)}`}
      preserveAspectRatio="none"
      aria-hidden="true"
      data-testid="clip-notes"
      data-note-count={notes.length}
    >
      <path className="clip-notes-playing" d={notesPath(playing, topPitch)} />
      {muted.length > 0 ? <path className="clip-notes-muted" d={notesPath(muted, topPitch)} /> : null}
    </svg>
  );
}

/**
 * A clip in its lane: positioned in CSS px from the song start (left = start x zoom, width = length x zoom),
 * coloured with Clip.color. MIDI clips show a note preview; audio clips their waveform, fades and gain
 * (AudioClipBody, T-033).
 * Position and size are also exposed as data attributes (beats) for tests and tools.
 * With a ClipEditingContext (T-028) the clip can be selected, dragged and resized by
 * either edge.
 */
export const ClipView = memo(function ClipView({
  clip,
  notes,
  peaks,
  pixelsPerBeat,
}: {
  clip: Clip;
  notes: readonly Note[] | undefined;
  /** Waveform peaks of an audio clip (undefined while loading, and for MIDI clips). */
  peaks: ClipPeaks | undefined;
  pixelsPerBeat: number;
}) {
  const style = {
    left: `${String(clip.start * pixelsPerBeat)}px`,
    width: `${String(clip.length * pixelsPerBeat)}px`,
    // Clip colour is project data from the engine, not a theme value.
    "--clip-color": clip.color,
  } as CSSProperties;
  const editing = useContext(ClipEditingContext);
  const selected = editing?.selected.has(clip.id) ?? false;
  return (
    <div
      className="clip"
      role="img"
      aria-label={`${clip.name} (${clip.kind} clip)${selected ? ", selected" : ""}`}
      title={clip.name}
      // Focusable so Enter can open a MIDI clip in the piano roll (handled in App, T-031).
      tabIndex={0}
      style={style}
      data-testid="clip"
      data-clip-id={clip.id}
      data-clip-kind={clip.kind}
      data-start={clip.start}
      data-length={clip.length}
      data-muted={clip.muted}
      data-selected={selected}
      data-drag-source={editing?.dragged.has(clip.id) === true || undefined}
      onPointerDown={editing === null ? undefined : (event) => editing.onClipPointerDown(event, clip)}
    >
      <div className="clip-title">{clip.name}</div>
      <div className="clip-body">
        {clip.kind === "midi" ? (
          <NotePreview notes={notes ?? []} length={clip.length} />
        ) : (
          <AudioClipBody clip={clip} peaks={peaks} pixelsPerBeat={pixelsPerBeat} />
        )}
      </div>
      {editing === null ? null : (
        <>
          <div
            className="clip-resize-start"
            data-clip-resize="start"
            data-testid="clip-resize-start"
            aria-hidden="true"
          />
          <div
            className="clip-resize-end"
            data-clip-resize="end"
            data-testid="clip-resize-end"
            aria-hidden="true"
          />
        </>
      )}
    </div>
  );
});
