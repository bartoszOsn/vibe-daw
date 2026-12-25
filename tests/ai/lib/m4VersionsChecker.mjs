// T-088: checker of the real-AI scenario "m4-versions" (tests/ai/m4-versions.md).
//
// Pure function over the engine state, no I/O: `checkM4Versions(state)` where state = { project (get_project),
// versions (list_versions), diffs: { beforeToAfter, afterToCurrent } (diff_versions), volumeLanes:
// [{ trackId, target, lane }] (get_automation of every volume lane of the open project), mp3 (mp3Header.mjs of
// the file at the baseline's export path), baseline (setup), toolCalls (optional transcript) }, as collected by
// m4VersionsProject.mjs collectM4Versions. Unit-tested in mcp-server/test/aiM4Checker.test.ts.
//
// Rules (documented in tests/ai/CHECKERS.md, keep both in sync):
//  R1 versions: list_versions has a user-saved (not automatic) version named "before" and one named "after"
//     (case-insensitive, trimmed; the last saved one if several), and "after" was saved after "before".
//  R2 rise: "after" has a volume automation that rises over the last 2 bars of the chorus (beats 24-32). The
//     points of "after" are read from the open project, so diff_versions after -> current must list no
//     automation change (the agent ends on "after", which it has to export anyway). A lane counts if it is the
//     master's volume or the volume of a non-return, unmuted track with an unmuted clip in beats 24-32, it is
//     enabled, its value rises by >= 1 dB from beat 24 to beat 32 and never falls in between (tolerance 0.01 dB).
//  R3 diff: diff_versions before -> after lists an added or changed (points) volume automation, on a lane that
//     passes R2 if there is one.
//  R4 MP3: the file at the baseline's export path is MPEG-1 Layer III, every audio frame 320 kbps (CBR),
//     44.1 or 48 kHz, frames up to the end of the file, and at least as long as the song (32 beats at 100 BPM,
//     19.2 s) minus 0.1 s.
import { M4_RISE_RANGE, M4_SONG_SECONDS, M4_VERSIONS_PROJECT, findVersion } from "./m4VersionsProject.mjs";

export const M4_MIN_RISE_DB = 1;
export const M4_BITRATE_KBPS = M4_VERSIONS_PROJECT.exportBitrateKbps;
export const M4_DURATION_TOLERANCE_SECONDS = 0.1;
const FALL_TOLERANCE_DB = 0.01;
const BEAT_EPSILON = 1e-6;
const { before: BEFORE, after: AFTER } = M4_VERSIONS_PROJECT.versionNames;

export const M4_CHECK_NAMES = {
  versions: `versions '${BEFORE}' and '${AFTER}' saved ('${AFTER}' after '${BEFORE}')`,
  rise: `'${AFTER}' has a volume automation rising by >= ${M4_MIN_RISE_DB} dB over the last 2 bars of the chorus (beats ${M4_RISE_RANGE.start}-${M4_RISE_RANGE.end})`,
  diff: `version.diff ${BEFORE} -> ${AFTER} lists the volume automation change`,
  mp3: `an MP3 at ${M4_BITRATE_KBPS} kbps (CBR) of the whole song at the requested path`,
};

const layerName = (layer) => ["?", "I", "II", "III"][layer] ?? String(layer);
const fmt = (value) => (typeof value === "number" ? String(Math.round(value * 100) / 100) : String(value));
const versionNumber = (version) => Number(String(version.id).slice(1));
const AUTOMATION_KINDS = new Set(["automationAdded", "automationChanged", "automationRemoved"]);

/**
 * Value of a lane at `beat` (points ordered by beat), from the left (`side` "left": the first of several points
 * at that beat) or the right ("right": the last). Between points the value is interpolated linearly (curves are
 * ignored: a curved segment is still monotonic between its two points). Before the first point the first value,
 * after the last point the last value.
 */
export function laneValueAt(points, beat, side) {
  const at = points.filter((p) => Math.abs(p.beat - beat) <= BEAT_EPSILON);
  if (at.length > 0) return (side === "left" ? at[0] : at[at.length - 1]).value;
  const previous = points.filter((p) => p.beat < beat).at(-1);
  const next = points.find((p) => p.beat > beat);
  if (!previous) return next.value;
  if (!next) return previous.value;
  return previous.value + ((next.value - previous.value) * (beat - previous.beat)) / (next.beat - previous.beat);
}

/**
 * How a lane moves over `range`: { start, end, rise, falls } with start = value just after range.start, end =
 * value just before range.end, falls = the value goes down somewhere in between (by more than the tolerance).
 */
export function laneRise(points, range) {
  const sorted = [...points].sort((a, b) => a.beat - b.beat);
  const values = [
    laneValueAt(sorted, range.start, "right"),
    ...sorted
      .filter((p) => p.beat > range.start + BEAT_EPSILON && p.beat < range.end - BEAT_EPSILON)
      .map((p) => p.value),
    laneValueAt(sorted, range.end, "left"),
  ];
  const falls = values.some((value, i) => i > 0 && value < values[i - 1] - FALL_TOLERANCE_DB);
  return { start: values[0], end: values[values.length - 1], rise: values[values.length - 1] - values[0], falls };
}

function channelOf(state, trackId) {
  if (trackId === "master") return { name: "master", ok: true };
  const track = (state.project?.tracks ?? []).find((t) => t.id === trackId);
  if (!track) return { name: trackId, ok: false, why: "unknown track" };
  if (track.kind === "return") return { name: track.name, ok: false, why: "return track" };
  if (track.muted === true) return { name: track.name, ok: false, why: "muted track" };
  const plays = (track.clips ?? []).some(
    (clip) =>
      clip.muted !== true &&
      clip.start < M4_RISE_RANGE.end - BEAT_EPSILON &&
      clip.start + clip.length > M4_RISE_RANGE.start + BEAT_EPSILON,
  );
  return plays ? { name: track.name, ok: true } : { name: track.name, ok: false, why: "no clip in the last 2 bars" };
}

/** Every volume lane of the open project with its verdict: [{ trackId, name, ok, detail }]. */
function risingLanes(state) {
  return (state.volumeLanes ?? []).map(({ trackId, lane }) => {
    const channel = channelOf(state, trackId);
    const points = lane?.points ?? [];
    if (points.length === 0)
      return { trackId, name: channel.name, ok: false, detail: `${channel.name} volume: no points` };
    const { start, end, rise, falls } = laneRise(points, M4_RISE_RANGE);
    const problems = [];
    if (!channel.ok) problems.push(channel.why);
    if (lane.enabled === false) problems.push("disabled");
    if (falls) problems.push("falls in between");
    if (rise < M4_MIN_RISE_DB) problems.push(rise <= 0 ? "no rise" : "rise too small");
    const detail = `${channel.name} volume ${fmt(start)} -> ${fmt(end)} dB (${rise >= 0 ? "+" : ""}${fmt(rise)} dB)${problems.length ? `: ${problems.join(", ")}` : ""}`;
    return { trackId, name: channel.name, ok: problems.length === 0, detail };
  });
}

function checkVersions(state) {
  if (state.versions?.error)
    return { ok: false, detail: `list_versions failed: ${JSON.stringify(state.versions.error)}` };
  const list = state.versions?.versions ?? [];
  const before = findVersion(list, BEFORE);
  const after = findVersion(list, AFTER);
  const names = list.map((v) => `${v.id} "${v.name}"${v.auto ? " (auto)" : ""}`).join(", ") || "none";
  const missing = [!before && `no version '${BEFORE}'`, !after && `no version '${AFTER}'`].filter(Boolean);
  if (missing.length) return { ok: false, detail: `${missing.join(", ")} (versions: ${names})` };
  if (versionNumber(after) <= versionNumber(before))
    return { ok: false, detail: `'${AFTER}' (${after.id}) was saved before '${BEFORE}' (${before.id})` };
  return { ok: true, detail: `${BEFORE} = ${before.id}, ${AFTER} = ${after.id} (versions: ${names})` };
}

function checkRise(state, lanes) {
  if (!findVersion(state.versions?.versions, AFTER)) return { ok: false, detail: `no version '${AFTER}'` };
  const sameAsCurrent = state.diffs?.afterToCurrent;
  if (!sameAsCurrent) return { ok: false, detail: `no diff '${AFTER}' -> current (not collected)` };
  if (sameAsCurrent.error)
    return { ok: false, detail: `diff '${AFTER}' -> current failed: ${JSON.stringify(sameAsCurrent.error)}` };
  const differs = (sameAsCurrent.changes ?? []).filter((c) => AUTOMATION_KINDS.has(c.kind));
  if (differs.length > 0)
    return {
      ok: false,
      detail: `the open project's automation differs from '${AFTER}' (${differs.map((c) => c.description).join("; ")}); the checker reads '${AFTER}' from the open project`,
    };
  if (lanes.length === 0) return { ok: false, detail: "no volume automation in the project" };
  const passing = lanes.filter((lane) => lane.ok);
  return { ok: passing.length > 0, detail: (passing.length ? passing : lanes).map((lane) => lane.detail).join("; ") };
}

function comparedNote(state) {
  if (!state.toolCalls) return "";
  const count = (tool) => state.toolCalls.filter((c) => c.tool === tool && c.ok).length;
  return ` (the agent compared: diff_versions x${count("diff_versions")}, toggle_ab_version x${count("toggle_ab_version")})`;
}

function checkDiff(state, lanes) {
  const diff = state.diffs?.beforeToAfter;
  if (!diff) return { ok: false, detail: `no diff (needs versions '${BEFORE}' and '${AFTER}')` };
  if (diff.error) return { ok: false, detail: `diff_versions failed: ${JSON.stringify(diff.error)}` };
  const volumeChanges = (diff.changes ?? []).filter(
    (c) =>
      c.target === "volume" &&
      (c.kind === "automationAdded" || (c.kind === "automationChanged" && c.property === "points")),
  );
  const rising = new Set(lanes.filter((lane) => lane.ok).map((lane) => lane.trackId));
  const matching = rising.size ? volumeChanges.filter((c) => rising.has(c.trackId)) : volumeChanges;
  const note = comparedNote(state);
  if (matching.length === 0)
    return {
      ok: false,
      detail: `${volumeChanges.length ? "no volume automation change on the rising lane" : "no volume automation change"}; summary: "${diff.summary}"${note}`,
    };
  return { ok: true, detail: `${matching.map((c) => c.description).join("; ")}${note}` };
}

function checkMp3(state) {
  const path = state.baseline?.exportPath;
  if (!path) return { ok: false, detail: "no baseline with the export path (check.mjs --baseline <file>)" };
  const mp3 = state.mp3;
  if (!mp3 || mp3.path !== path) return { ok: false, detail: `the file ${path} was not read` };
  if (!mp3.exists) return { ok: false, detail: `no file at ${path}` };
  if (mp3.version === undefined) return { ok: false, detail: `${path}: not an MP3 (${mp3.error})` };
  const problems = [];
  if (mp3.version !== 1 || mp3.layer !== 3)
    problems.push(`MPEG-${mp3.version} Layer ${layerName(mp3.layer)}, not MPEG-1 Layer III`);
  if (mp3.bitratesKbps.length !== 1 || mp3.bitratesKbps[0] !== M4_BITRATE_KBPS)
    problems.push(`bit rate ${mp3.bitratesKbps.join("/") || "?"} kbps, not ${M4_BITRATE_KBPS} CBR`);
  if (![44100, 48000].includes(mp3.sampleRate)) problems.push(`sample rate ${mp3.sampleRate}`);
  if (!mp3.ok) problems.push(mp3.error);
  if (mp3.durationSeconds < M4_SONG_SECONDS - M4_DURATION_TOLERANCE_SECONDS) problems.push("shorter than the song");
  const detail = `${path}: MPEG-${mp3.version} Layer ${layerName(mp3.layer)}, ${mp3.bitratesKbps.join("/")} kbps, ${mp3.sampleRate} Hz, ${mp3.channelMode}, ${mp3.audioFrames} frames = ${fmt(mp3.durationSeconds)} s (song ${fmt(M4_SONG_SECONDS)} s)${mp3.tag ? `, ${mp3.tag} tag` : ""}`;
  return { ok: problems.length === 0, detail: problems.length ? `${detail}: ${problems.join(", ")}` : detail };
}

/** @returns {{ ok: boolean, checks: { name: string, ok: boolean, detail: string }[] }} */
export function checkM4Versions(state) {
  const lanes = risingLanes(state);
  const results = {
    versions: checkVersions(state),
    rise: checkRise(state, lanes),
    diff: checkDiff(state, lanes),
    mp3: checkMp3(state),
  };
  const checks = Object.entries(results).map(([key, result]) => ({ name: M4_CHECK_NAMES[key], ...result }));
  return { ok: checks.every((check) => check.ok), checks };
}
