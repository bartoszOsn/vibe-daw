import type { Track } from "@vibe-daw/schema";
import { type CSSProperties, memo } from "react";
import { ClipView } from "../arrangement/ClipView";
import type { NotesByClip } from "../arrangement/useClipNotes";

// Ableton-like palette (--track-palette-N in theme/tokens.css); a track's colour is derived from its id
// so it stays stable.
const TRACK_PALETTE_SIZE = 8;

function colorFor(id: string): string {
  let hash = 0;
  for (const char of id) hash = (hash * 31 + char.charCodeAt(0)) >>> 0;
  return `var(--track-palette-${hash % TRACK_PALETTE_SIZE})`;
}

const kindLabel: Record<Track["kind"], string> = { midi: "MIDI", audio: "Audio" };

/** A track's lane: its clips at their beat positions over the bar grid (grid spacing from CSS variables). */
const Lane = memo(function Lane({
  track,
  notes,
  pixelsPerBeat,
}: {
  track: Track;
  notes: NotesByClip;
  pixelsPerBeat: number;
}) {
  return (
    <div className="lane" data-testid={`lane-${track.id}`}>
      {track.clips.map((clip) => (
        <ClipView key={clip.id} clip={clip} notes={notes.get(clip.id)?.notes} pixelsPerBeat={pixelsPerBeat} />
      ))}
    </div>
  );
});

/** Track rows: lane on the left (scrolls with the timeline), header on the right (stays in view). */
export const TrackList = memo(function TrackList({
  tracks,
  loaded,
  notes,
  pixelsPerBeat,
}: {
  tracks: readonly Track[];
  loaded: boolean;
  notes: NotesByClip;
  pixelsPerBeat: number;
}) {
  return (
    <div className="tracks-area">
      <ul className="tracks" aria-label="Tracks">
        {tracks.map((track) => (
          <li
            key={track.id}
            className="track"
            aria-label={track.name}
            data-track-id={track.id}
            data-track-kind={track.kind}
            style={{ "--track-color": colorFor(track.id) } as CSSProperties}
          >
            <Lane track={track} notes={notes} pixelsPerBeat={pixelsPerBeat} />
            <div className="track-header">
              <span className="track-name">{track.name}</span>
              <span className={`kind-badge kind-${track.kind}`} title={`${kindLabel[track.kind]} track`}>
                {kindLabel[track.kind]}
              </span>
            </div>
          </li>
        ))}
      </ul>
      {loaded && tracks.length === 0 ? <p className="tracks-empty">No tracks yet</p> : null}
    </div>
  );
});
