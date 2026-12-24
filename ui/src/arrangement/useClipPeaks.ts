// Waveform peaks of the project's audio clips for the arrangement (T-033), from clip.getPeaks (ADR-043).
//
// Resolution: peaksPointsPerBeat(zoom, clip length), a power of two of at least one point per CSS pixel, so
// zooming only refetches when the zoom crosses a power of two, and never more than 65536 points per call.
// Cache: per clip, a few resolutions of the clip's current audio content. The content key holds everything
// the peaks depend on (audio file, offset, length, gain, tempo, warp); moving a clip changes none of them, so a
// move never refetches. While a request is pending the closest cached resolution (or the previous content)
// stays visible, so zooming or editing does not make the waveform flicker. Requests are debounced, so a fast
// Ctrl+wheel zoom only fetches the level it ends at.
import type { Clip, PeakChannel, Project } from "@vibe-daw/schema";
import { useEffect, useMemo, useRef, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import { peaksPointsPerBeat } from "./waveform";

export interface ClipPeaks {
  /** Content key the peaks were fetched for (see contentKey). */
  key: string;
  pointsPerBeat: number;
  points: number;
  channels: readonly PeakChannel[];
  /** Clip gain the peaks include (clip.getPeaks applies it), to preview gain changes by scaling. */
  gainDb: number;
}

export type PeaksByClip = ReadonlyMap<string, ClipPeaks>;

/** Resolutions kept per clip (for the current content). */
const RESOLUTIONS_PER_CLIP = 4;
/** Wait after the last zoom or edit before fetching (ms). */
const FETCH_DELAY_MS = 80;
const DEFAULT_TEMPO = 120;

/** Everything clip.getPeaks depends on, besides the resolution. */
function contentKey(clip: Clip, tempoBpm: number): string {
  const warp = clip.warp?.sourceBpm ?? "";
  return [clip.audioFile ?? "", clip.offset ?? 0, clip.length, clip.gainDb ?? 0, tempoBpm, warp].join("|");
}

/** Clips to draw a waveform for. Looped ones have none until clip.getPeaks supports them (T-120, T-158). */
function audioClips(project: Project | null): Clip[] {
  return (
    project?.tracks.flatMap((track) =>
      track.clips.filter((clip) => clip.kind === "audio" && clip.loop === undefined),
    ) ?? []
  );
}

/** Cached peaks of one clip, newest last. */
type Cache = ReadonlyMap<string, readonly ClipPeaks[]>;

/** The entry to draw: the wanted resolution, else the closest one of the same content, else the newest. */
function best(entries: readonly ClipPeaks[] | undefined, key: string, ppb: number): ClipPeaks | undefined {
  if (entries === undefined || entries.length === 0) return undefined;
  const same = entries.filter((entry) => entry.key === key);
  if (same.length === 0) return entries[entries.length - 1];
  const distance = (entry: ClipPeaks): number => Math.abs(Math.log2(entry.pointsPerBeat / ppb));
  return same.reduce((closest, entry) => (distance(entry) < distance(closest) ? entry : closest));
}

export function useClipPeaks(
  client: EngineClient,
  status: ConnectionStatus,
  project: Project | null,
  pixelsPerBeat: number,
): PeaksByClip {
  const [cache, setCache] = useState<Cache>(() => new Map());
  const inFlight = useRef(new Set<string>());
  const latestProject = useRef(project);
  const tempoBpm = project?.tempoBpm ?? DEFAULT_TEMPO;

  useEffect(() => {
    latestProject.current = project;
    if (project === null || status !== "open") return;
    const wanted: { clip: Clip; key: string; ppb: number }[] = [];
    for (const clip of audioClips(project)) {
      const key = contentKey(clip, tempoBpm);
      const ppb = peaksPointsPerBeat(pixelsPerBeat, clip.length);
      const have = cache.get(clip.id)?.some((entry) => entry.key === key && entry.pointsPerBeat === ppb);
      if (have !== true) wanted.push({ clip, key, ppb });
    }
    if (wanted.length === 0) return;
    const timer = setTimeout(() => {
      for (const { clip, key, ppb } of wanted) {
        const requestKey = `${clip.id}\n${key}\n${String(ppb)}`;
        if (inFlight.current.has(requestKey)) continue;
        inFlight.current.add(requestKey);
        const request = () => client.call("clip.getPeaks", { clipId: clip.id, pointsPerBeat: ppb });
        request()
          // One retry covers a transient failure; a deleted clip or a lost connection fails again and the
          // next snapshot or reconnect tries again.
          .catch(request)
          .then(
            ({ points, channels }) => {
              setCache((previous) => {
                const present = new Map(
                  audioClips(latestProject.current).map((current) => [current.id, current]),
                );
                const current = present.get(clip.id);
                if (current === undefined) return previous;
                const next = new Map([...previous].filter(([id]) => present.has(id)));
                // A late answer for content that has changed since is only worth showing if nothing else is.
                const currentKey = contentKey(current, latestProject.current?.tempoBpm ?? DEFAULT_TEMPO);
                if (key !== currentKey && (next.get(clip.id)?.length ?? 0) > 0) return next;
                // Drop resolutions of older content once the current content has arrived.
                const kept = (next.get(clip.id) ?? []).filter(
                  (entry) => entry.key === key && entry.pointsPerBeat !== ppb,
                );
                const entry = { key, pointsPerBeat: ppb, points, channels, gainDb: clip.gainDb ?? 0 };
                return next.set(clip.id, [...kept, entry].slice(-RESOLUTIONS_PER_CLIP));
              });
            },
            () => undefined,
          )
          .finally(() => inFlight.current.delete(requestKey));
      }
    }, FETCH_DELAY_MS);
    return () => clearTimeout(timer);
  }, [client, status, project, pixelsPerBeat, tempoBpm, cache]);

  return useMemo(() => {
    const shown = new Map<string, ClipPeaks>();
    for (const clip of audioClips(project)) {
      const entry = best(
        cache.get(clip.id),
        contentKey(clip, tempoBpm),
        peaksPointsPerBeat(pixelsPerBeat, clip.length),
      );
      if (entry !== undefined) shown.set(clip.id, entry);
    }
    return shown;
  }, [cache, project, pixelsPerBeat, tempoBpm]);
}
