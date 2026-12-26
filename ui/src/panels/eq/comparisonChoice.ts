// Which track the EQ graphs of a channel show for comparison (T-166). View state, like folded devices: it is not part of
// the project and changes nothing in the sound, so it needs no command. Kept for the session per channel, so it survives
// folding, closing the chain and other selections, and all EQs of a channel share it. It ends when the other track is
// deleted (also if that is undone) and with another project, but not with another version of it (A/B comparison).
import type { Project, Track } from "@vibe-daw/schema";
import { createContext, useCallback, useContext, useMemo, useState } from "react";
import { MASTER_ID } from "../../mixer/meterStore";

export interface ComparisonChoices {
  tracks: readonly Track[];
  /** The other track by channel (track id or "master"). */
  choices: ReadonlyMap<string, string>;
  choose: (channelId: string, otherId: string | null) => void;
}

const NO_TRACKS: readonly Track[] = [];
const NO_CHOICES: ReadonlyMap<string, string> = new Map();

export const ComparisonContext = createContext<ComparisonChoices>({
  tracks: NO_TRACKS,
  choices: NO_CHOICES,
  choose: () => undefined,
});

/** Without the choices of and for tracks that are gone; the same object if nothing is gone. */
export function withoutGone(
  choices: ReadonlyMap<string, string>,
  tracks: readonly Track[],
): ReadonlyMap<string, string> {
  const ids = new Set([MASTER_ID, ...tracks.map(({ id }) => id)]);
  const kept = [...choices].filter(([channelId, otherId]) => ids.has(channelId) && ids.has(otherId));
  return kept.length === choices.size ? choices : new Map(kept);
}

/** For the app: `projectNumber` tells projects apart (useEngineProject). */
export function useComparisonChoices(project: Project | null, projectNumber: number): ComparisonChoices {
  const [state, setState] = useState({ projectNumber, choices: NO_CHOICES });
  let { choices } = state;
  if (state.projectNumber !== projectNumber) choices = NO_CHOICES;
  if (project !== null) choices = withoutGone(choices, project.tracks);
  if (state.projectNumber !== projectNumber || state.choices !== choices)
    setState({ projectNumber, choices });

  const choose = useCallback((channelId: string, otherId: string | null): void => {
    setState((current) => {
      const next = new Map(current.choices);
      if (otherId === null) next.delete(channelId);
      else next.set(channelId, otherId);
      return { ...current, choices: next };
    });
  }, []);
  const tracks = project?.tracks ?? NO_TRACKS;
  return useMemo(() => ({ tracks, choices, choose }), [tracks, choices, choose]);
}

export interface Comparison {
  tracks: readonly Track[];
  otherId: string | null;
  choose: (otherId: string | null) => void;
}

/** For the EQ panel of a channel. */
export function useComparison(channelId: string): Comparison {
  const { tracks, choices, choose } = useContext(ComparisonContext);
  return {
    tracks,
    otherId: choices.get(channelId) ?? null,
    choose: (otherId) => choose(channelId, otherId),
  };
}
