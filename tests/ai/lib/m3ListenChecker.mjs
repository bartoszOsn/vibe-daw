// T-068: checker of the real-AI scenario "m3-listen" (tests/ai/m3-listen.md).
//
// Pure function over the collected state, no I/O: `checkM3Listen({ project, analysis, baseline, toolCalls })`
//  - project:   the result of `get_project` after the agent's run,
//  - analysis:  { <track id>: measurement } of every non-return track after the run (m3ListenProject.mjs
//               measureTracks: analyze_audio of the track alone over the 4-bar loop),
//  - baseline:  the same measurement of the unchanged prepared project ({ tracks: { <track id>: measurement } },
//               written by setup.mjs m3-listen to <dir>/m3-listen-baseline.json),
//  - toolCalls: the agent's tool calls ([{ tool, args, ok }], lib/toolCalls.mjs, from the stream-json transcript
//               or the bridge call log); undefined when no transcript was given.
// check.mjs collects it (`check.mjs m3-listen --transcript <file> --baseline <file>`). Unit-tested in
// mcp-server/test/aiM3Checker.test.ts.
//
// Rules (documented in tests/ai/CHECKERS.md, keep both in sync). The offending track is the one non-return track
// named "Keys" (case-insensitive, trimmed) of the prepared project; if there is not exactly one, R2 fails.
//  R1 listened: the transcript has at least one successful call of an analysis tool (analyze_audio or
//     audition_plugin, ADR-088).
//  R2 fixed: re-analysed alone, the offending track is quieter by >= 4 dB integrated loudness OR has >= 3 dB
//     less power in the lowMid band (250-500 Hz) than in the baseline; it must stay audible (integrated
//     loudness above -60 LUFS) and must not be muted (muting or deleting it is not a fix).

import { M3_LISTEN_PROJECT } from "./m3ListenProject.mjs";

export const M3_OFFENDING_TRACK_NAME = M3_LISTEN_PROJECT.tracks[M3_LISTEN_PROJECT.offending].name;
export const M3_ANALYSIS_TOOLS = ["analyze_audio", "audition_plugin"];
export const M3_MIN_LEVEL_DROP_DB = 4;
export const M3_MIN_LOW_MID_DROP_DB = 3;
export const M3_MIN_AUDIBLE_LUFS = -60;

const CHECK_NAMES = {
  listened: `the agent listened (a successful ${M3_ANALYSIS_TOOLS.join(" or ")} call in the transcript)`,
  fixed: `the offending track is >= ${M3_MIN_LEVEL_DROP_DB} dB quieter or has >= ${M3_MIN_LOW_MID_DROP_DB} dB less low-mid energy (still audible, not muted)`,
};

const fmt = (value) => (typeof value === "number" ? String(Math.round(value * 100) / 100) : String(value));
const sameName = (a, b) => String(a).trim().toLowerCase() === String(b).trim().toLowerCase();

function checkListened(toolCalls) {
  if (!Array.isArray(toolCalls)) return { ok: false, detail: "no transcript given (check.mjs --transcript <file>)" };
  const analysis = toolCalls.filter((call) => M3_ANALYSIS_TOOLS.includes(call.tool));
  const ok = analysis.filter((call) => call.ok);
  const counts = M3_ANALYSIS_TOOLS.map((tool) => `${tool} x${ok.filter((call) => call.tool === tool).length}`);
  const failedNote = analysis.length > ok.length ? `, ${analysis.length - ok.length} failed` : "";
  return {
    ok: ok.length > 0,
    detail: `${toolCalls.length} tool calls; successful analysis calls: ${counts.join(", ")}${failedNote}`,
  };
}

function checkFixed(state) {
  const tracks = (state.project?.tracks ?? []).filter((track) => track.kind !== "return");
  const candidates = tracks.filter((track) => sameName(track.name, M3_OFFENDING_TRACK_NAME));
  if (candidates.length !== 1)
    return {
      ok: false,
      detail: `expected exactly one track named "${M3_OFFENDING_TRACK_NAME}", found ${candidates.length} (tracks: ${tracks
        .map((track) => `"${track.name}"`)
        .join(", ")})`,
    };
  const track = candidates[0];
  const before = Object.values(state.baseline?.tracks ?? {}).find((m) => sameName(m.name, M3_OFFENDING_TRACK_NAME));
  if (!before) return { ok: false, detail: "no baseline of the prepared project (check.mjs --baseline <file>)" };
  const after = state.analysis?.[track.id];
  if (!after) return { ok: false, detail: `no analysis of track ${track.id} after the run` };

  const levelDrop = before.integratedLufs - after.integratedLufs;
  const lowMidDrop = before.bandsDb.lowMid - after.bandsDb.lowMid;
  const detail =
    `integrated ${fmt(after.integratedLufs)} LUFS (prepared ${fmt(before.integratedLufs)}, ` +
    `${fmt(-levelDrop)} dB), lowMid ${fmt(after.bandsDb.lowMid)} dB (prepared ${fmt(before.bandsDb.lowMid)}, ` +
    `${fmt(-lowMidDrop)} dB)`;
  const silenced = !(after.integratedLufs > M3_MIN_AUDIBLE_LUFS);
  const muted = track.muted === true;
  const ok = !silenced && !muted && (levelDrop >= M3_MIN_LEVEL_DROP_DB || lowMidDrop >= M3_MIN_LOW_MID_DROP_DB);
  return { ok, detail: `${detail}${silenced ? ", silenced" : ""}${muted ? ", muted" : ""}` };
}

/** @returns {{ ok: boolean, checks: { name: string, ok: boolean, detail: string }[] }} */
export function checkM3Listen(state) {
  const results = { listened: checkListened(state.toolCalls), fixed: checkFixed(state) };
  const checks = Object.entries(results).map(([key, result]) => ({ name: CHECK_NAMES[key], ...result }));
  return { ok: checks.every((check) => check.ok), checks };
}
