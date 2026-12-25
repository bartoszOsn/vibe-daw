// T-058: checker of the real-AI scenario "m2-mix" (tests/ai/m2-mix.md).
//
// Pure function over the engine state, no I/O: `checkM2Mix({ project, notes, parameters })` where `project` is
// the result of `get_project` and `parameters` maps device ids to their `list_parameters_device` parameters
// (tests/ai/lib/mcpStdio.mjs readProjectState). Unit-tested in mcp-server/test/aiM2Checker.test.ts.
//
// Rules (documented in tests/ai/CHECKERS.md, keep both in sync). The chord track is the one MIDI track named
// "Chords" (case-insensitive, trimmed) of the prepared project (m2MixProject.mjs); if there is not exactly one,
// every rule fails.
//  R1 volume: the chord track's volumeDb is below its initial value (0 dB) by more than 0.01 dB and above
//     -inf (-100 dB), and the track is not muted (silencing is not "sitting behind").
//  R2 pan: -0.5 <= pan <= -0.05 (slightly left).
//  R3 reverb return: some track of kind "return" that is not muted and not at -inf has a built-in "reverb"
//     device that is not bypassed, and the chord track has a send to that return with levelDb > -100 (-inf).
//  R4 EQ low cut: the chord track has a built-in "eq" device that is not bypassed whose low shelf cuts:
//     lowShelfGain <= -1 dB with lowShelfFreq <= 500 Hz (the built-in EQ has no separate low-cut filter; its
//     low shelf is the band that reduces the low end).

import { M2_MIX_PROJECT } from "./m2MixProject.mjs";

/** Initial values of the chord track in the prepared project. */
export const M2_INITIAL_CHORD_VOLUME_DB = M2_MIX_PROJECT.tracks.chords.volumeDb;
export const M2_CHORD_TRACK_NAME = M2_MIX_PROJECT.tracks.chords.name;
export const M2_PAN_RANGE = { min: -0.5, max: -0.05 };
/** Send/fader level that means -inf (schema Send/mixer.setVolume). */
export const MINUS_INF_DB = -100;
export const M2_LOW_SHELF_MAX_GAIN_DB = -1;
export const M2_LOW_SHELF_MAX_FREQ_HZ = 500;

const VOLUME_EPSILON_DB = 0.01;
const PAN_EPSILON = 1e-6;

const CHECK_NAMES = {
  volume: `chord volume below its initial ${M2_INITIAL_CHORD_VOLUME_DB} dB (not muted or silenced)`,
  pan: `chord pan slightly left (${M2_PAN_RANGE.min} to ${M2_PAN_RANGE.max})`,
  reverb: "a return with a reverb fed by a send from the chord track",
  eq: `an EQ on the chord track cuts the low end (low shelf <= ${M2_LOW_SHELF_MAX_GAIN_DB} dB at <= ${M2_LOW_SHELF_MAX_FREQ_HZ} Hz)`,
};

const fmt = (value) => (typeof value === "number" ? String(Math.round(value * 1000) / 1000) : String(value));

/** The value (in its unit) of a device parameter from the state's `parameters`, or undefined. */
function parameterValue(state, deviceId, parameterId) {
  const parameter = (state.parameters?.[deviceId] ?? []).find((p) => p.id === parameterId);
  return parameter?.value;
}

function checkVolume(chords) {
  const { volumeDb, muted } = chords;
  const ok =
    typeof volumeDb === "number" &&
    volumeDb < M2_INITIAL_CHORD_VOLUME_DB - VOLUME_EPSILON_DB &&
    volumeDb > MINUS_INF_DB &&
    muted !== true;
  return { ok, detail: `volumeDb = ${fmt(volumeDb)}${muted ? ", muted" : ""}` };
}

function checkPan(chords) {
  const { pan } = chords;
  const ok = typeof pan === "number" && pan >= M2_PAN_RANGE.min - PAN_EPSILON && pan <= M2_PAN_RANGE.max + PAN_EPSILON;
  return { ok, detail: `pan = ${fmt(pan)}` };
}

function checkReverbReturn(state, chords) {
  const returns = state.project.tracks.filter((track) => track.kind === "return");
  if (returns.length === 0) return { ok: false, detail: "no return track" };
  const findings = [];
  for (const ret of returns) {
    const reverbs = (ret.devices ?? []).filter((device) => device.pluginId === "reverb");
    const activeReverb = reverbs.some((device) => device.bypassed !== true);
    const send = (chords.sends ?? []).find((s) => s.returnTrackId === ret.id);
    const audible = ret.muted !== true && typeof ret.volumeDb === "number" && ret.volumeDb > MINUS_INF_DB;
    const sendOk = send !== undefined && typeof send.levelDb === "number" && send.levelDb > MINUS_INF_DB;
    const parts = [
      reverbs.length === 0 ? "no reverb" : activeReverb ? "reverb" : "reverb bypassed",
      send === undefined ? "no send from the chords" : `chord send ${fmt(send.levelDb)} dB`,
    ];
    if (!audible) parts.push(ret.muted === true ? "muted" : `volumeDb ${fmt(ret.volumeDb)}`);
    if (activeReverb && sendOk && audible) return { ok: true, detail: `return "${ret.name}": ${parts.join(", ")}` };
    findings.push(`return "${ret.name}": ${parts.join(", ")}`);
  }
  return { ok: false, detail: findings.join("; ") };
}

function checkEq(state, chords) {
  const eqs = (chords.devices ?? []).filter((device) => device.pluginId === "eq");
  if (eqs.length === 0) return { ok: false, detail: "no EQ on the chord track" };
  const findings = [];
  for (const eq of eqs) {
    const gain = parameterValue(state, eq.id, "lowShelfGain");
    const freq = parameterValue(state, eq.id, "lowShelfFreq");
    const detail = `EQ "${eq.name}": lowShelfGain ${fmt(gain)} dB, lowShelfFreq ${fmt(freq)} Hz${eq.bypassed ? ", bypassed" : ""}`;
    const ok =
      eq.bypassed !== true &&
      typeof gain === "number" &&
      typeof freq === "number" &&
      gain <= M2_LOW_SHELF_MAX_GAIN_DB &&
      freq <= M2_LOW_SHELF_MAX_FREQ_HZ;
    if (ok) return { ok: true, detail };
    findings.push(detail);
  }
  return { ok: false, detail: findings.join("; ") };
}

/** @returns {{ ok: boolean, checks: { name: string, ok: boolean, detail: string }[] }} */
export function checkM2Mix(state) {
  const tracks = state.project?.tracks ?? [];
  const candidates = tracks.filter(
    (track) => track.kind === "midi" && String(track.name).trim().toLowerCase() === M2_CHORD_TRACK_NAME.toLowerCase(),
  );
  let checks;
  if (candidates.length !== 1) {
    const detail = `expected exactly one MIDI track named "${M2_CHORD_TRACK_NAME}", found ${candidates.length} (tracks: ${tracks
      .map((track) => `"${track.name}"`)
      .join(", ")})`;
    checks = Object.values(CHECK_NAMES).map((name) => ({ name, ok: false, detail }));
  } else {
    const chords = candidates[0];
    const results = {
      volume: checkVolume(chords),
      pan: checkPan(chords),
      reverb: checkReverbReturn(state, chords),
      eq: checkEq(state, chords),
    };
    checks = Object.entries(results).map(([key, result]) => ({ name: CHECK_NAMES[key], ...result }));
  }
  return { ok: checks.every((check) => check.ok), checks };
}
