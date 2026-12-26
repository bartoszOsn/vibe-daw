// The other track on the EQ graph (T-166): what can be chosen, and what the graph has to say about the choice.
import type { Track } from "@vibe-daw/schema";
import { MASTER_ID } from "../../mixer/meterStore";

export interface Compared {
  otherId: string;
  /** False if one contains the other: they share their sound, so everything would be marked. */
  marked: boolean;
  /** Why nothing is marked or drawn, if there is a reason. */
  note: string | null;
}

/** The ids of the groups a track is in, from the inside out. */
function groupsOf(tracks: readonly Track[], id: string): string[] {
  const parentId = tracks.find((track) => track.id === id)?.parentId;
  return parentId === undefined ? [] : [parentId, ...groupsOf(tracks, parentId)];
}

/** All tracks and groups but the own one, in the order of the project, indented as they are grouped. */
export function comparisonOptions(
  tracks: readonly Track[],
  ownId: string,
): readonly { id: string; label: string }[] {
  return tracks
    .filter(({ id }) => id !== ownId)
    .map(({ id, name }) => ({ id, label: "\u2003".repeat(groupsOf(tracks, id).length) + name }));
}

/** Why a track cannot be heard (track.setMute, track.setSolo), or null. */
function silencedBy(tracks: readonly Track[], id: string): string | null {
  const track = tracks.find((candidate) => candidate.id === id);
  if (track === undefined) return null; // the master
  const around = groupsOf(tracks, id);
  if (track.muted || tracks.some((other) => other.muted && around.includes(other.id))) return "muted";
  if (track.kind === "return" || !tracks.some(({ soloed }) => soloed)) return null;
  const plays = tracks.some(
    (other) =>
      other.soloed &&
      (other.id === id || around.includes(other.id) || groupsOf(tracks, other.id).includes(id)),
  );
  return plays ? null : "silent (solo)";
}

export function compareWith(
  tracks: readonly Track[],
  ownId: string,
  otherId: string | null,
): Compared | null {
  const other = tracks.find(({ id }) => id === otherId);
  if (other === undefined) return null;
  const own = tracks.find(({ id }) => id === ownId);
  const nameOf = (track: Track | undefined): string => track?.name ?? "Master";
  const containing = (outer: string, inner: string): boolean =>
    outer === MASTER_ID || groupsOf(tracks, inner).includes(outer);
  const result = (note: string | null, marked = true): Compared => ({ otherId: other.id, marked, note });

  for (const track of [other, own]) {
    const reason = track === undefined ? null : silencedBy(tracks, track.id);
    if (reason !== null) return result(`${nameOf(track)} is ${reason}`);
  }
  if (containing(ownId, other.id)) return result(`No marks: ${other.name} is part of ${nameOf(own)}`, false);
  if (containing(other.id, ownId)) return result(`No marks: ${nameOf(own)} is part of ${other.name}`, false);
  return result(null);
}
