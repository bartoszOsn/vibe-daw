// Where a track or group lands when it is moved in the track list (T-123): turns a gap between rows into the
// index of track.move. The list is flat, in display order: everything in a group directly follows it.
// The UI only reorders within a group for now; gaps where the track would have to change its group are no
// move (dragging into and out of groups comes with T-160).
import type { Track } from "@vibe-daw/schema";

export type TrackNode = Pick<Track, "id" | "parentId">;

/** The rows [start, end) of a track with everything in it (one row unless it is a group), null if unknown. */
export function trackBlock(
  tracks: readonly TrackNode[],
  trackId: string,
): { start: number; end: number } | null {
  const start = tracks.findIndex((track) => track.id === trackId);
  if (start < 0) return null;
  const inside = new Set([trackId]);
  let end = start + 1;
  for (; end < tracks.length; end++) {
    const track = tracks[end];
    if (track?.parentId === undefined || !inside.has(track.parentId)) break;
    inside.add(track.id);
  }
  return { start, end };
}

/**
 * The track.move index (the position without the rows that move along) for dropping a track at `gap`:
 * 0 = above the first row, n = below row n - 1. Null if nothing would move, or if the gap is not a place
 * directly in the group the track is in (in no group: any place between other tracks' groups).
 */
export function dropIndex(tracks: readonly TrackNode[], trackId: string, gap: number): number | null {
  const block = trackBlock(tracks, trackId);
  if (block === null || gap < 0 || gap > tracks.length) return null;
  if (gap >= block.start && gap <= block.end) return null;

  // A gap is a place in the group in front of one of its tracks, or behind everything in it.
  const parentId = tracks[block.start]?.parentId;
  const groupEnd = parentId === undefined ? tracks.length : trackBlock(tracks, parentId)?.end;
  const below = tracks[gap];
  if (gap !== groupEnd && (below === undefined || below.parentId !== parentId)) return null;
  return gap < block.start ? gap : gap - (block.end - block.start);
}

/** The track.move index one place up (-1) or down (1) within the track's group, null if there is none. */
export function neighbourIndex(
  tracks: readonly TrackNode[],
  trackId: string,
  direction: -1 | 1,
): number | null {
  const block = trackBlock(tracks, trackId);
  if (block === null) return null;
  for (
    let gap = direction < 0 ? block.start - 1 : block.end + 1;
    gap >= 0 && gap <= tracks.length;
    gap += direction
  ) {
    const index = dropIndex(tracks, trackId, gap);
    if (index !== null) return index;
  }
  return null;
}
