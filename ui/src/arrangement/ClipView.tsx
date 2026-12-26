import type { Clip, ClipLoop, Note } from "@vibe-daw/schema";
import { type CSSProperties, memo, useContext, useMemo } from "react";
import { LoopSign } from "../components/LoopSign";
import { AudioClipBody } from "./AudioClipBody";
import { LoopMarks, LoopRepeats } from "./LoopRepeats";
import { notesInLoop } from "./clipRepeats";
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

/** The pitch rows a preview of `notes` shows. */
function pitchRows(notes: readonly PreviewNote[]): { topPitch: number; span: number } {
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
  return { topPitch: low + span - 1, span };
}

function NotePaths({ notes, topPitch }: { notes: readonly PreviewNote[]; topPitch: number }) {
  const playing = notes.filter((note) => !note.muted);
  const muted = notes.filter((note) => note.muted);
  return (
    <>
      <path className="clip-notes-playing" d={notesPath(playing, topPitch)} />
      {muted.length > 0 ? <path className="clip-notes-muted" d={notesPath(muted, topPitch)} /> : null}
    </>
  );
}

export function NotePreview({ notes, length }: { notes: readonly PreviewNote[]; length: number }) {
  if (notes.length === 0) return null;
  const { topPitch, span } = pitchRows(notes);
  return (
    <svg
      className="clip-notes"
      viewBox={`0 0 ${String(length)} ${String(span)}`}
      preserveAspectRatio="none"
      aria-hidden="true"
      data-testid="clip-notes"
      data-note-count={notes.length}
    >
      <NotePaths notes={notes} topPitch={topPitch} />
    </svg>
  );
}

const NO_NOTES: readonly Note[] = [];

/** The notes of a looped clip in every repeat (T-219). */
function LoopedNotePreview({
  clip,
  loop,
  notes,
  pixelsPerBeat,
}: {
  clip: Clip;
  loop: ClipLoop;
  notes: readonly Note[];
  pixelsPerBeat: number;
}) {
  const played = useMemo(() => notesInLoop(notes, loop), [notes, loop]);
  if (played.length === 0) return null;
  const { topPitch, span } = pitchRows(played);
  return (
    <LoopRepeats
      clip={clip}
      loop={loop}
      pixelsPerBeat={pixelsPerBeat}
      rows={span}
      className="clip-notes clip-repeats"
      data-testid="clip-notes"
      data-note-count={played.length}
      pass={(dense) => (
        <NotePaths
          // Too narrow to show when a note plays: only its pitch.
          notes={dense ? played.map((note) => ({ ...note, start: 0, length: loop.length })) : played}
          topPitch={topPitch}
        />
      )}
    />
  );
}

/**
 * A clip in its lane: positioned in CSS px from the song start (left = start x zoom, width = length x zoom),
 * coloured with Clip.color. MIDI clips show a note preview; audio clips their waveform, fades and gain
 * (AudioClipBody, T-033).
 * Position and size are also exposed as data attributes (beats) for tests and tools.
 * A looped clip shows every repeat, marks where they begin and a loop sign (LoopRepeats, T-219).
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
      aria-label={`${clip.name} (${clip.kind} clip)${clip.loop === undefined ? "" : ", looped"}${selected ? ", selected" : ""}`}
      title={
        clip.loop === undefined
          ? clip.name
          : `${clip.name} (looped, repeats every ${String(Number(clip.loop.length.toFixed(3)))} beats)`
      }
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
      onContextMenu={editing === null ? undefined : () => editing.onClipContextMenu(clip)}
    >
      <div className="clip-title">
        <LoopSign clip={clip} testId="clip-loop-sign" />
        {clip.name}
      </div>
      {clip.loop === undefined ? null : (
        <LoopMarks clip={clip} loop={clip.loop} pixelsPerBeat={pixelsPerBeat} />
      )}
      <div className="clip-body">
        {clip.kind === "midi" ? (
          clip.loop === undefined ? (
            <NotePreview notes={notes ?? NO_NOTES} length={clip.length} />
          ) : (
            <LoopedNotePreview
              clip={clip}
              loop={clip.loop}
              notes={notes ?? NO_NOTES}
              pixelsPerBeat={pixelsPerBeat}
            />
          )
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
