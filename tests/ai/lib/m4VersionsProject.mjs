// T-088: the prepared project of the real-AI scenario "m4-versions" (tests/ai/m4-versions.md) and the engine
// reads of its checker.
//
// `prepareM4Versions(client, dir)` builds it in the running engine only through MCP tools (the command layer): an
// 8-bar song at 100 BPM (loop off) with three MIDI tracks, each with two clips named after their section
//   "Verse"  bars 1-4 (beats 0-16)
//   "Chorus" bars 5-8 (beats 16-32): the clearly marked chorus, which is also the end of the song, so "the last
//            2 bars" (bars 7-8, beats 24-32) mean the same whether read as the chorus' or the song's
//   Drums - built-in Sampler (kick, snare, hat; samples generated into <dir>/samples), -6 dB
//   Bass  - built-in Synth, -6 dB
//   Chords - built-in Synth, -6 dB
// no automation, no versions; saves it as <dir>/m4-versions.vibe (versions need a saved project), creates the
// export folder <dir>/exports and writes <dir>/m4-versions-baseline.json with the export path the prompt asks
// for (`{{setupDir}}/exports/after.mp3`, see prompt.mjs --setup-dir), which the checker reads the MP3 from.
//
// `collectM4Versions(client, state)` is the checker's extra engine read (check.mjs COLLECTORS, read-only):
// list_versions, diff_versions before -> after and after -> current, the points of every volume lane of the
// open project (get_automation) and the header of the MP3 at the baseline's export path (mp3Header.mjs).
import { existsSync, mkdirSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { hatWav, kickWav, snareWav } from "./m2MixProject.mjs";
import { parseMp3 } from "./mp3Header.mjs";

export const M4_VERSIONS_PROJECT = {
  tempoBpm: 100,
  beatsPerBar: 4,
  /** Sections in beats; the chorus ends the song. */
  verse: { name: "Verse", start: 0, end: 16 },
  chorus: { name: "Chorus", start: 16, end: 32 },
  tracks: {
    drums: { name: "Drums", instrument: "sampler", volumeDb: -6 },
    bass: { name: "Bass", instrument: "synth", volumeDb: -6 },
    chords: { name: "Chords", instrument: "synth", volumeDb: -6 },
  },
  versionNames: { before: "before", after: "after" },
  /** The export the prompt asks for, relative to the setup dir (the prompt says {{setupDir}}/exports/after.mp3). */
  exportPath: ["exports", "after.mp3"],
  exportBitrateKbps: 320,
  projectFolder: "m4-versions.vibe",
  baselineFile: "m4-versions-baseline.json",
};

/** The last 2 bars of the chorus (beats 24-32), where the volume must rise. */
export const M4_RISE_RANGE = {
  start: M4_VERSIONS_PROJECT.chorus.end - 2 * M4_VERSIONS_PROJECT.beatsPerBar,
  end: M4_VERSIONS_PROJECT.chorus.end,
};
/** Length of the song in seconds (end of the chorus at the project tempo). */
export const M4_SONG_SECONDS = (M4_VERSIONS_PROJECT.chorus.end * 60) / M4_VERSIONS_PROJECT.tempoBpm;

/**
 * The user-saved version named `name` (case-insensitive, trimmed; automatic versions do not count); the last
 * saved one if there are several. @returns {{ id: string, name: string } | undefined}
 */
export function findVersion(versions, name) {
  const wanted = name.trim().toLowerCase();
  const matches = (versions ?? []).filter(
    (version) => version.auto !== true && String(version.name).trim().toLowerCase() === wanted,
  );
  return matches.at(-1);
}

/** Am - F - C - G in the verse, F - G - Am - Am in the chorus (whole notes, one chord per bar). */
const CHORDS = {
  verse: [
    [57, 60, 64],
    [53, 57, 60],
    [55, 60, 64],
    [55, 59, 62],
  ],
  chorus: [
    [53, 57, 60],
    [55, 59, 62],
    [57, 60, 64],
    [57, 60, 64],
  ],
};
const BASS_ROOTS = { verse: [33, 29, 36, 31], chorus: [29, 31, 33, 33] };

function drumNotes(section) {
  const notes = [];
  for (let beat = 0; beat < 16; ++beat) {
    notes.push({ pitch: beat % 2 === 0 ? 36 : 38, start: beat, length: 0.25, velocity: beat % 2 === 0 ? 120 : 105 });
    // The chorus drives a little more: 8th hats in the verse, 16th hats in the chorus.
    const offsets = section === "chorus" ? [0, 0.25, 0.5, 0.75] : [0, 0.5];
    for (const offset of offsets)
      notes.push({ pitch: 42, start: beat + offset, length: 0.125, velocity: offset === 0 ? 95 : 70 });
  }
  return notes;
}

const bassNotes = (section) =>
  BASS_ROOTS[section].flatMap((pitch, bar) =>
    Array.from({ length: 8 }, (_, i) => ({ pitch, start: bar * 4 + i * 0.5, length: 0.4, velocity: i % 2 ? 90 : 110 })),
  );
const chordNotes = (section) =>
  CHORDS[section].flatMap((chord, bar) => chord.map((pitch) => ({ pitch, start: bar * 4, length: 4, velocity: 90 })));

const NOTES = { drums: drumNotes, bass: bassNotes, chords: chordNotes };

/**
 * Builds the prepared project in the engine behind `client` (an McpStdioClient with write access), saves it to
 * `<dir>/m4-versions.vibe`, creates `<dir>/exports` and writes the baseline. Replaces whatever project is open.
 * Returns the ids of the created tracks.
 */
export async function prepareM4Versions(client, dir) {
  const call = (name, args) => client.callToolOrThrow(name, args);
  const samples = join(dir, "samples");
  mkdirSync(samples, { recursive: true });
  const sampleFiles = { kick: kickWav(), snare: snareWav(), hat: hatWav() };
  for (const [name, wav] of Object.entries(sampleFiles)) writeFileSync(join(samples, `${name}.wav`), wav);

  const { tempoBpm, verse, chorus } = M4_VERSIONS_PROJECT;
  await call("new_project", { tempoBpm });
  await call("set_loop_transport", { enabled: false, start: 0, length: chorus.end });

  const ids = {};
  for (const [key, spec] of Object.entries(M4_VERSIONS_PROJECT.tracks)) {
    const { track } = await call("create_track", { kind: "midi", name: spec.name });
    ids[key] = track.id;
    const { device } = await call("add_instrument_device", { trackId: track.id, pluginId: spec.instrument });
    await call("set_volume_mixer", { trackId: track.id, volumeDb: spec.volumeDb });
    for (const [section, range] of [
      ["verse", verse],
      ["chorus", chorus],
    ]) {
      const { clip } = await call("create_midi_clip", {
        trackId: track.id,
        start: range.start,
        length: range.end - range.start,
        name: range.name,
      });
      await call("add_notes", { clipId: clip.id, notes: NOTES[key](section) });
    }
    if (spec.instrument === "sampler")
      await call("set_sounds_sampler", {
        deviceId: device.id,
        sounds: [
          { filePath: join(samples, "kick.wav"), rootNote: 36, lowNote: 36, highNote: 36 },
          { filePath: join(samples, "snare.wav"), rootNote: 38, lowNote: 38, highNote: 38 },
          { filePath: join(samples, "hat.wav"), rootNote: 42, lowNote: 42, highNote: 42, gainDb: -4 },
        ],
      });
  }

  await call("save_project", { path: join(dir, M4_VERSIONS_PROJECT.projectFolder) });
  mkdirSync(join(dir, M4_VERSIONS_PROJECT.exportPath[0]), { recursive: true });
  const baseline = {
    scenario: "m4-versions",
    exportPath: join(dir, ...M4_VERSIONS_PROJECT.exportPath),
    chorus: { start: chorus.start, end: chorus.end },
    riseRange: M4_RISE_RANGE,
  };
  writeFileSync(join(dir, M4_VERSIONS_PROJECT.baselineFile), `${JSON.stringify(baseline, null, 2)}\n`);
  return ids;
}

/** The MP3 at `path`: { path, exists, sizeBytes, modified, ...parseMp3 } (exists: false if there is no file). */
export function readMp3(path) {
  if (!existsSync(path) || !statSync(path).isFile()) return { path, exists: false };
  const stat = statSync(path);
  return {
    path,
    exists: true,
    sizeBytes: stat.size,
    modified: stat.mtime.toISOString(),
    ...parseMp3(readFileSync(path)),
  };
}

/** A tool result, or { error } when the tool failed (e.g. no versions: never throws for tool errors). */
async function tryTool(client, name, args) {
  const { isError, value } = await client.callTool(name, args);
  return isError ? { error: value?.error ?? value } : value;
}

/**
 * The checker's extra reads (read-only tools only): { versions, diffs: { beforeToAfter, afterToCurrent },
 * volumeLanes: [{ trackId, target, lane }], mp3 }. `state.project` is the open project, `state.baseline` the
 * setup's baseline (export path); a missing baseline leaves `mp3` out.
 */
export async function collectM4Versions(client, state) {
  const versions = await tryTool(client, "list_versions", {});
  const before = findVersion(versions.versions, M4_VERSIONS_PROJECT.versionNames.before);
  const after = findVersion(versions.versions, M4_VERSIONS_PROJECT.versionNames.after);
  const diffs = {};
  if (before && after)
    diffs.beforeToAfter = await tryTool(client, "diff_versions", { from: before.id, to: after.id, maxChanges: 1000 });
  if (after)
    diffs.afterToCurrent = await tryTool(client, "diff_versions", { from: after.id, to: "current", maxChanges: 1000 });

  const volumeLanes = [];
  const channels = [...(state.project.tracks ?? []), ...(state.project.master ? [state.project.master] : [])];
  for (const channel of channels)
    for (const summary of channel.automation ?? [])
      if (summary.target === "volume") {
        const trackId = channel === state.project.master ? "master" : channel.id;
        const { lane } = await client.callToolOrThrow("get_automation", { trackId, target: summary.target });
        volumeLanes.push({ trackId, target: summary.target, lane });
      }

  const exportPath = state.baseline?.exportPath;
  return { versions, diffs, volumeLanes, ...(exportPath ? { mp3: readMp3(exportPath) } : {}) };
}
