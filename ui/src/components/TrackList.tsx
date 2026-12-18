import type { Track } from "@vibe-daw/schema";
import type { CSSProperties } from "react";

// Ableton-like palette; a track's colour is derived from its id so it stays stable.
const trackColors = ["#ff9f43", "#f5d547", "#7bd389", "#4fc3d9", "#8c9eff", "#e57fd8", "#ff6f61", "#b5e655"];

function colorFor(id: string): string {
  let hash = 0;
  for (const char of id) hash = (hash * 31 + char.charCodeAt(0)) >>> 0;
  return trackColors[hash % trackColors.length] ?? "#ff9f43";
}

const kindLabel: Record<Track["kind"], string> = { midi: "MIDI", audio: "Audio" };

export function TrackList({ tracks, loaded }: { tracks: readonly Track[]; loaded: boolean }) {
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
            <div className="lane" />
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
}
