// Automation lanes in the arrangement (T-078): view state (automation mode, the target each track's lane
// shows) and the engine data the lanes draw. Everything shown comes from the engine: project.get /
// project.changed carry per-track summaries {target, enabled, pointCount, pointsHash} (ADR-086), the
// points come from automation.get and are cached by pointsHash (fetched again only when the hash changes,
// like the notes preview), the target chooser lists automation.listTargets (fetched again when the track's
// devices or sends change). Edits go through automation.setPoints / automation.setEnabled, one undo step
// per gesture (a breakpoint drag sends its points live, T-102: automation.setPoints calls with `gesture`).
import type {
  AutomationLane,
  AutomationPoint,
  AutomationSetPointsParams,
  AutomationTarget,
  Gesture,
  Project,
  Track,
} from "@vibe-daw/schema";
import { createContext, useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from "react";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";

export interface CachedLane {
  /** pointsHash the points were requested for. */
  hash: string;
  points: readonly AutomationPoint[];
}

/** Key of a lane cache entry. */
export const laneKey = (trackId: string, target: string): string => `${trackId}\n${target}`;

/** Targets of one track and the devices/sends key they were listed for. */
interface CachedTargets {
  key: string;
  targets: readonly AutomationTarget[];
}

/** What the automation rows need; provided through AutomationContext while automation mode is on. */
export interface AutomationValue {
  canEdit: boolean;
  pixelsPerBeat: number;
  /** Width of the timeline in px (the lanes' width). */
  timelineWidth: number;
  /** Edit snap step in beats (as for clips, ADR-047); Alt disables snapping. */
  snapStep: number;
  lanes: ReadonlyMap<string, CachedLane>;
  targets: ReadonlyMap<string, CachedTargets>;
  /** The target the user chose for a track's lane, if any. */
  chosen: ReadonlyMap<string, string>;
  choose(trackId: string, target: string): void;
  /**
   * One automation.setPoints; resolves to the lane after the change, or null on failure (reported, except
   * for the live calls of a gesture: its "end" call reports). With `gesture` it is one call of a live
   * breakpoint drag (T-102, see engine/liveGesture.ts).
   */
  setPoints(
    trackId: string,
    target: string,
    request: Pick<AutomationSetPointsParams, "points" | "start" | "end">,
    gesture?: Gesture,
  ): Promise<AutomationLane | null>;
  /** One automation.setEnabled; resolves to the lane after the change, or null on failure (reported). */
  setEnabled(trackId: string, target: string, enabled: boolean): Promise<AutomationLane | null>;
}

export const AutomationContext = createContext<AutomationValue | null>(null);

/** The target a track's lane shows: the chosen one while it exists, else its first automated target, else volume. */
export function shownTarget(
  track: Track,
  chosen: string | undefined,
  targets: readonly AutomationTarget[] | undefined,
): string {
  if (chosen !== undefined) {
    const exists =
      targets === undefined
        ? chosen === "volume" || chosen === "pan" || track.automation.some((a) => a.target === chosen)
        : targets.some((t) => t.target === chosen);
    if (exists) return chosen;
  }
  return track.automation[0]?.target ?? "volume";
}

/** Key of what decides a track's target list: its devices and its sends. */
function targetsKey(track: Track): string {
  return [
    ...track.devices.map((device) => `d${device.id}`),
    ...track.sends.map((s) => `s${s.returnTrackId}`),
  ].join(",");
}

/** First wait (ms) before a failed fetch is tried again; doubled per failure up to FETCH_BACKOFF_MAX_MS. */
export const FETCH_BACKOFF_MS = 1000;
export const FETCH_BACKOFF_MAX_MS = 30_000;

/**
 * Failed fetches per request key (lane + pointsHash, or track + devices/sends key): a failed request is not
 * tried again before its back-off has passed (1 s, 2 s, 4 s .. 30 s), however many project.changed arrive
 * meanwhile, and only its first failure is reported. A new key (hash change) starts afresh.
 */
export class FetchBackoff {
  private readonly failures = new Map<string, { count: number; until: number }>();

  /** Milliseconds until `key` may be fetched again (0: now). */
  remaining(key: string, now: number): number {
    const failure = this.failures.get(key);
    return failure === undefined ? 0 : Math.max(0, failure.until - now);
  }

  /** Records a failure of `key` at `now`; `first` for its first failure (the one to report). */
  failed(key: string, now: number): { first: boolean; wait: number } {
    const count = (this.failures.get(key)?.count ?? 0) + 1;
    const wait = Math.min(FETCH_BACKOFF_MAX_MS, FETCH_BACKOFF_MS * 2 ** (count - 1));
    this.failures.set(key, { count, until: now + wait });
    return { first: count === 1, wait };
  }

  succeeded(key: string): void {
    this.failures.delete(key);
  }

  /** Forgets every failure (a reconnect retries at once). */
  clear(): void {
    this.failures.clear();
  }
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

export function useAutomation({
  client,
  status,
  project,
  canEdit,
  pixelsPerBeat,
  timelineWidth,
  snapStep,
  onError,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  project: Project | null;
  canEdit: boolean;
  pixelsPerBeat: number;
  timelineWidth: number;
  snapStep: number;
  onError: (message: string) => void;
}): { shown: boolean; toggle: () => void; value: AutomationValue } {
  const [shown, setShown] = useState(false);
  const toggle = useCallback(() => setShown((value) => !value), []);
  const [chosen, setChosen] = useState<ReadonlyMap<string, string>>(() => new Map());
  const [lanes, setLanes] = useState<ReadonlyMap<string, CachedLane>>(() => new Map());
  const [targets, setTargets] = useState<ReadonlyMap<string, CachedTargets>>(() => new Map());
  const inFlight = useRef(new Set<string>());
  const backoff = useRef(new FetchBackoff());
  // A retry once a back-off has passed, even if no project.changed arrives meanwhile.
  const [retryTick, setRetryTick] = useState(0);
  const retryTimer = useRef<{ id: ReturnType<typeof setTimeout>; at: number } | null>(null);
  const scheduleRetry = useCallback((delay: number) => {
    const at = performance.now() + delay;
    const pending = retryTimer.current;
    if (pending !== null) {
      if (pending.at <= at) return; // An earlier retry runs both effects anyway.
      clearTimeout(pending.id);
    }
    const id = setTimeout(() => {
      retryTimer.current = null;
      setRetryTick((tick) => tick + 1);
    }, delay);
    retryTimer.current = { id, at };
  }, []);
  useEffect(
    () => () => {
      if (retryTimer.current !== null) clearTimeout(retryTimer.current.id);
      retryTimer.current = null;
    },
    [],
  );
  // A reconnect retries failed fetches at once.
  useEffect(() => {
    if (status !== "open") backoff.current.clear();
  }, [status]);
  const latest = useRef({ client, canEdit, onError, project });
  useLayoutEffect(() => {
    latest.current = { client, canEdit, onError, project };
  });

  // Points of the lanes shown, per pointsHash.
  useEffect(() => {
    if (!shown || project === null || status !== "open") return;
    let nextRetry = Number.POSITIVE_INFINITY;
    for (const track of project.tracks) {
      const target = shownTarget(track, chosen.get(track.id), targets.get(track.id)?.targets);
      const summary = track.automation.find((entry) => entry.target === target);
      if (summary === undefined) continue;
      const key = laneKey(track.id, target);
      const hash = summary.pointsHash;
      if (lanes.get(key)?.hash === hash) continue;
      const request = `points\n${key}\n${hash}`;
      if (inFlight.current.has(request)) continue;
      const wait = backoff.current.remaining(request, performance.now());
      if (wait > 0) {
        nextRetry = Math.min(nextRetry, wait);
        continue;
      }
      inFlight.current.add(request);
      const get = () => client.call("automation.get", { trackId: track.id, target });
      get()
        // One retry covers a transient failure; after that the request backs off (FetchBackoff).
        .catch(get)
        .then(
          ({ lane }) => {
            backoff.current.succeeded(request);
            setLanes((previous) => {
              const present = new Set(latest.current.project?.tracks.map((t) => t.id) ?? []);
              const next = new Map(
                [...previous].filter(([entry]) => present.has(entry.slice(0, entry.indexOf("\n")))),
              );
              return next.set(key, { hash, points: lane.points });
            });
          },
          (reason: unknown) => {
            const { first, wait: retryIn } = backoff.current.failed(request, performance.now());
            // A track deleted meanwhile is no error (its lane is gone).
            const present = latest.current.project?.tracks.some((t) => t.id === track.id) ?? false;
            if (first && present)
              latest.current.onError(`Could not load the ${target} automation: ${errorText(reason)}`);
            if (present) scheduleRetry(retryIn);
          },
        )
        .finally(() => inFlight.current.delete(request));
    }
    if (Number.isFinite(nextRetry)) scheduleRetry(nextRetry);
  }, [client, status, project, shown, chosen, lanes, targets, retryTick, scheduleRetry]);

  // Target lists of the tracks, per devices/sends key.
  useEffect(() => {
    if (!shown || project === null || status !== "open") return;
    let nextRetry = Number.POSITIVE_INFINITY;
    for (const track of project.tracks) {
      const key = targetsKey(track);
      if (targets.get(track.id)?.key === key) continue;
      const request = `targets\n${track.id}\n${key}`;
      if (inFlight.current.has(request)) continue;
      const wait = backoff.current.remaining(request, performance.now());
      if (wait > 0) {
        nextRetry = Math.min(nextRetry, wait);
        continue;
      }
      inFlight.current.add(request);
      client
        .call("automation.listTargets", { trackId: track.id })
        .then(
          (result) => {
            backoff.current.succeeded(request);
            setTargets((previous) => {
              const present = new Set(latest.current.project?.tracks.map((t) => t.id) ?? []);
              const next = new Map([...previous].filter(([id]) => present.has(id)));
              return next.set(track.id, { key, targets: result.targets });
            });
          },
          (reason: unknown) => {
            const { first, wait: retryIn } = backoff.current.failed(request, performance.now());
            const present = latest.current.project?.tracks.some((t) => t.id === track.id) ?? false;
            if (first && present)
              latest.current.onError(`Could not list the automation targets: ${errorText(reason)}`);
            if (present) scheduleRetry(retryIn);
          },
        )
        .finally(() => inFlight.current.delete(request));
    }
    if (Number.isFinite(nextRetry)) scheduleRetry(nextRetry);
  }, [client, status, project, shown, targets, retryTick, scheduleRetry]);

  const choose = useCallback((trackId: string, target: string) => {
    setChosen((previous) => new Map(previous).set(trackId, target));
  }, []);

  const setPoints = useCallback<AutomationValue["setPoints"]>((trackId, target, request, gesture) => {
    if (!latest.current.canEdit) return Promise.resolve(null);
    const params =
      gesture === undefined ? { trackId, target, ...request } : { trackId, target, ...request, gesture };
    return latest.current.client.call("automation.setPoints", params).then(
      ({ lane }) => lane,
      (reason: unknown) => {
        if (gesture === undefined || gesture.phase === "end")
          latest.current.onError(`Could not edit the automation: ${errorText(reason)}`);
        return null;
      },
    );
  }, []);

  const setEnabled = useCallback<AutomationValue["setEnabled"]>((trackId, target, enabled) => {
    if (!latest.current.canEdit) return Promise.resolve(null);
    return latest.current.client.call("automation.setEnabled", { trackId, target, enabled }).then(
      ({ lane }) => lane,
      (reason: unknown) => {
        latest.current.onError(`Could not re-enable the automation: ${errorText(reason)}`);
        return null;
      },
    );
  }, []);

  const value = useMemo<AutomationValue>(
    () => ({
      canEdit,
      pixelsPerBeat,
      timelineWidth,
      snapStep,
      lanes,
      targets,
      chosen,
      choose,
      setPoints,
      setEnabled,
    }),
    [canEdit, pixelsPerBeat, timelineWidth, snapStep, lanes, targets, chosen, choose, setPoints, setEnabled],
  );
  return { shown, toggle, value };
}
