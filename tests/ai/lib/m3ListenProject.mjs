// T-068: the prepared project of the real-AI scenario "m3-listen" (tests/ai/m3-listen.md).
//
// `prepareM3Listen(client, dir)` builds it in the running engine only through MCP tools (the command layer): a
// 4-bar loop at 96 BPM with four MIDI tracks
//   Drums - built-in Sampler (kick, snare, hat; samples generated into <dir>/samples), -12 dB
//   Bass  - built-in Synth, -12 dB
//   Keys  - built-in Synth playing low-mid chords, -10 dB, followed by a built-in EQ whose mid band 1 boosts
//           300 Hz by 9 dB: the offending track, measured alone about 10 dB louder (integrated loudness)
//           than the loudest other track and muddy (200-400 Hz)
//   Lead  - built-in Synth, -14 dB
// The faders leave the full mix about 2 dB below full scale, so clipping is not the most obvious problem.
// saves it as <dir>/m3-listen.vibe and writes the baseline measurement of every track (analyze_audio of the
// track alone over the 4 bars, `measureTracks`) to <dir>/m3-listen-baseline.json, which the checker
// (m3ListenChecker.mjs, via `check.mjs m3-listen --baseline <file>`) compares the agent's result against.
import { mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { hatWav, kickWav, snareWav } from "./m2MixProject.mjs";

export const M3_LISTEN_PROJECT = {
  tempoBpm: 96,
  bars: 4,
  tracks: {
    drums: { name: "Drums", volumeDb: -12 },
    bass: { name: "Bass", volumeDb: -12 },
    keys: { name: "Keys", volumeDb: -10 },
    lead: { name: "Lead", volumeDb: -14 },
  },
  /** Key in `tracks` of the track that is too loud and muddy. */
  offending: "keys",
  /** The EQ after the offending track's synth: a 9 dB bell at 300 Hz (the "mud"). */
  muddyEq: { mid1Freq: 300, mid1Gain: 9, mid1Q: 1 },
  projectFolder: "m3-listen.vibe",
  baselineFile: "m3-listen-baseline.json",
};

const BEATS = M3_LISTEN_PROJECT.bars * 4;
/** The range every measurement uses (the 4-bar loop, in beats). */
export const M3_RANGE = { start: 0, end: BEATS };

/** Am - F - C - G, low-mid voicings (fundamentals ~110-330 Hz). */
const CHORDS = [
  [45, 52, 57, 60, 64],
  [41, 48, 53, 57, 60],
  [48, 52, 55, 60, 64],
  [43, 50, 55, 59, 62],
];
const BASS_ROOTS = [33, 29, 36, 31];
/** A short motif per bar in the 5th octave (quarter notes). */
const LEAD = [
  [76, 72, 74, 76],
  [77, 76, 74, 72],
  [79, 76, 72, 76],
  [74, 71, 74, 79],
];

function drumNotes() {
  const notes = [];
  for (let beat = 0; beat < BEATS; ++beat) {
    notes.push({ pitch: beat % 2 === 0 ? 36 : 38, start: beat, length: 0.25, velocity: beat % 2 === 0 ? 120 : 105 });
    for (const offset of [0, 0.5])
      notes.push({ pitch: 42, start: beat + offset, length: 0.125, velocity: offset ? 70 : 95 });
  }
  return notes;
}

const bassNotes = () =>
  BASS_ROOTS.flatMap((pitch, bar) =>
    Array.from({ length: 8 }, (_, i) => ({ pitch, start: bar * 4 + i * 0.5, length: 0.4, velocity: i % 2 ? 90 : 110 })),
  );
const keysNotes = () =>
  CHORDS.flatMap((chord, bar) => chord.map((pitch) => ({ pitch, start: bar * 4, length: 4, velocity: 100 })));
const leadNotes = () =>
  LEAD.flatMap((motif, bar) => motif.map((pitch, i) => ({ pitch, start: bar * 4 + i, length: 0.9, velocity: 96 })));

/**
 * The measurement a checker compares: integrated loudness, true peak and the power of each spectral band of an
 * analyze_audio result. @returns {{ integratedLufs: number, truePeakDb: number, bandsDb: Record<string, number> }}
 */
export function summarizeAnalysis(result) {
  return {
    integratedLufs: result.levels.integratedLufs,
    truePeakDb: result.levels.truePeakDb,
    bandsDb: Object.fromEntries(result.spectrum.bands.map((band) => [band.name, band.powerDb])),
  };
}

/**
 * Measures every non-return track of the open project alone over `M3_RANGE` (analyze_audio, target "tracks":
 * clips, devices and fader, without mute/solo, sends or the master chain; no spectrogram). Read-only.
 * @returns {Promise<Record<string, { name: string, integratedLufs: number, truePeakDb: number, bandsDb: Record<string, number> }>>}
 *   keyed by track id
 */
export async function measureTracks(client, project) {
  const measured = {};
  for (const track of project.tracks ?? []) {
    if (track.kind === "return") continue;
    const result = await client.callToolOrThrow("analyze_audio", {
      target: "tracks",
      trackIds: [track.id],
      ...M3_RANGE,
      spectrogram: false,
    });
    measured[track.id] = { name: track.name, ...summarizeAnalysis(result) };
  }
  return measured;
}

/**
 * Builds the prepared project in the engine behind `client` (an McpStdioClient with write access), saves it to
 * `<dir>/m3-listen.vibe` and writes the baseline to `<dir>/m3-listen-baseline.json`. Replaces whatever project
 * is open. Returns the ids of the created tracks.
 */
export async function prepareM3Listen(client, dir) {
  const call = (name, args) => client.callToolOrThrow(name, args);
  const samples = join(dir, "samples");
  mkdirSync(samples, { recursive: true });
  const sampleFiles = { kick: kickWav(), snare: snareWav(), hat: hatWav() };
  for (const [name, wav] of Object.entries(sampleFiles)) writeFileSync(join(samples, `${name}.wav`), wav);

  await call("new_project", { tempoBpm: M3_LISTEN_PROJECT.tempoBpm });
  await call("set_loop_transport", { enabled: true, start: 0, length: BEATS });

  const ids = {};
  const build = async (key, instrument, notes) => {
    const spec = M3_LISTEN_PROJECT.tracks[key];
    const { track } = await call("create_track", { kind: "midi", name: spec.name });
    ids[key] = track.id;
    const { device } = await call("add_instrument_device", { trackId: track.id, pluginId: instrument });
    if (spec.volumeDb !== 0) await call("set_volume_mixer", { trackId: track.id, volumeDb: spec.volumeDb });
    const { clip } = await call("create_midi_clip", { trackId: track.id, start: 0, length: BEATS, name: spec.name });
    await call("add_notes", { clipId: clip.id, notes });
    return { trackId: track.id, deviceId: device.id };
  };

  const drums = await build("drums", "sampler", drumNotes());
  await call("set_sounds_sampler", {
    deviceId: drums.deviceId,
    sounds: [
      { filePath: join(samples, "kick.wav"), rootNote: 36, lowNote: 36, highNote: 36 },
      { filePath: join(samples, "snare.wav"), rootNote: 38, lowNote: 38, highNote: 38 },
      { filePath: join(samples, "hat.wav"), rootNote: 42, lowNote: 42, highNote: 42, gainDb: -4 },
    ],
  });
  await build("bass", "synth", bassNotes());
  const keys = await build("keys", "synth", keysNotes());
  const { device: eq } = await call("add_effect_device", { trackId: keys.trackId, pluginId: "eq" });
  for (const [parameterId, value] of Object.entries(M3_LISTEN_PROJECT.muddyEq))
    await call("set_parameter_device", { deviceId: eq.id, parameterId, value });
  await build("lead", "synth", leadNotes());

  await call("save_project", { path: join(dir, M3_LISTEN_PROJECT.projectFolder) });

  const project = await call("get_project");
  const baseline = { scenario: "m3-listen", range: M3_RANGE, tracks: await measureTracks(client, project) };
  writeFileSync(join(dir, M3_LISTEN_PROJECT.baselineFile), `${JSON.stringify(baseline, null, 2)}\n`);
  return ids;
}
