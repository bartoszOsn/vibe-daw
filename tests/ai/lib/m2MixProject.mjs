// T-058: the prepared project of the real-AI scenario "m2-mix" (tests/ai/m2-mix.md).
//
// `prepareM2Mix(client, dir)` builds it in the running engine only through MCP tools (the command layer), so
// the agent starts from a known, deterministic project: a 4-bar loop at 96 BPM with three MIDI tracks
//   Drums  - built-in Sampler (kick C1, snare D1, hat F#1; samples generated into <dir>/samples), 0 dB, centre
//   Bass   - built-in Synth, -3 dB, centre
//   Chords - built-in Synth, 0 dB, centre, no effects, no sends
// no return tracks, and saves it as <dir>/m2-mix.vibe. `M2_MIX_PROJECT` holds the values the checker
// (m2MixChecker.mjs) compares against, e.g. the chord track's initial volume.
import { mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";

export const M2_MIX_PROJECT = {
  tempoBpm: 96,
  bars: 4,
  tracks: {
    drums: { name: "Drums", volumeDb: 0, pan: 0 },
    bass: { name: "Bass", volumeDb: -3, pan: 0 },
    chords: { name: "Chords", volumeDb: 0, pan: 0 },
  },
  projectFolder: "m2-mix.vibe",
};

const SAMPLE_RATE = 48000;
const BEATS = M2_MIX_PROJECT.bars * 4;

/** 16-bit PCM mono WAV of `seconds` from a sample function (values -1..1, clipped). */
function monoWav(seconds, sample) {
  const frames = Math.round(seconds * SAMPLE_RATE);
  const dataBytes = frames * 2;
  const wav = Buffer.alloc(44 + dataBytes);
  wav.write("RIFF", 0, "ascii");
  wav.writeUInt32LE(36 + dataBytes, 4);
  wav.write("WAVE", 8, "ascii");
  wav.write("fmt ", 12, "ascii");
  wav.writeUInt32LE(16, 16);
  wav.writeUInt16LE(1, 20); // PCM
  wav.writeUInt16LE(1, 22);
  wav.writeUInt32LE(SAMPLE_RATE, 24);
  wav.writeUInt32LE(SAMPLE_RATE * 2, 28);
  wav.writeUInt16LE(2, 32);
  wav.writeUInt16LE(16, 34);
  wav.write("data", 36, "ascii");
  wav.writeUInt32LE(dataBytes, 40);
  for (let i = 0; i < frames; ++i)
    wav.writeInt16LE(Math.round(Math.max(-1, Math.min(1, sample(i / SAMPLE_RATE))) * 32767), 44 + i * 2);
  return wav;
}

/** Deterministic white noise in -1..1 (32-bit LCG with a fixed seed). */
function noise() {
  let state = 0x2545f491;
  return () => {
    state = (Math.imul(state, 1664525) + 1013904223) >>> 0;
    return state / 0x80000000 - 1;
  };
}

/** Kick: a 60 Hz -> 45 Hz sine with an exponential decay. */
export function kickWav() {
  let phase = 0;
  return monoWav(0.4, (t) => {
    phase += (2 * Math.PI * (45 + 15 * Math.exp(-t * 20))) / SAMPLE_RATE;
    return 0.9 * Math.exp(-t * 8) * Math.sin(phase);
  });
}

/** Snare: a 180 Hz body plus decaying noise. */
export function snareWav() {
  const white = noise();
  return monoWav(
    0.25,
    (t) => 0.5 * Math.exp(-t * 25) * Math.sin(2 * Math.PI * 180 * t) + 0.4 * Math.exp(-t * 18) * white(),
  );
}

/** Hi-hat: inharmonic high partials with a fast decay. */
export function hatWav() {
  const partials = [3150, 4710, 6330, 8170, 9920];
  return monoWav(0.12, (t) => {
    const sum = partials.reduce((acc, f) => acc + Math.sin(2 * Math.PI * f * t), 0);
    return (0.5 * Math.exp(-t * 40) * sum) / partials.length;
  });
}

/** Am - F - C - G, one chord per bar (whole notes). */
const CHORDS = [
  [57, 60, 64],
  [53, 57, 60],
  [55, 60, 64],
  [55, 59, 62],
];
/** Bass roots per bar (A1, F1, C2, G1), played as eighth notes. */
const BASS_ROOTS = [33, 29, 36, 31];

function drumNotes() {
  const notes = [];
  for (let beat = 0; beat < BEATS; ++beat) {
    notes.push({ pitch: beat % 2 === 0 ? 36 : 38, start: beat, length: 0.25, velocity: beat % 2 === 0 ? 120 : 105 });
    for (const offset of [0, 0.5])
      notes.push({ pitch: 42, start: beat + offset, length: 0.125, velocity: offset ? 70 : 95 });
  }
  return notes;
}

function bassNotes() {
  return BASS_ROOTS.flatMap((pitch, bar) =>
    Array.from({ length: 8 }, (_, i) => ({ pitch, start: bar * 4 + i * 0.5, length: 0.4, velocity: i % 2 ? 90 : 110 })),
  );
}

function chordNotes() {
  return CHORDS.flatMap((chord, bar) => chord.map((pitch) => ({ pitch, start: bar * 4, length: 4, velocity: 90 })));
}

/**
 * Builds the prepared project in the engine behind `client` (an McpStdioClient with write access) and saves it
 * to `<dir>/m2-mix.vibe`. Replaces whatever project is open. Returns the ids of the created tracks.
 */
export async function prepareM2Mix(client, dir) {
  const call = (name, args) => client.callToolOrThrow(name, args);
  const samples = join(dir, "samples");
  mkdirSync(samples, { recursive: true });
  const sampleFiles = { kick: kickWav(), snare: snareWav(), hat: hatWav() };
  for (const [name, wav] of Object.entries(sampleFiles)) writeFileSync(join(samples, `${name}.wav`), wav);

  await call("new_project", { tempoBpm: M2_MIX_PROJECT.tempoBpm });
  await call("set_loop_transport", { enabled: true, start: 0, length: BEATS });

  const ids = {};
  const build = async (key, instrument, notes) => {
    const spec = M2_MIX_PROJECT.tracks[key];
    const { track } = await call("create_track", { kind: "midi", name: spec.name });
    ids[key] = track.id;
    const { device } = await call("add_instrument_device", { trackId: track.id, pluginId: instrument });
    if (spec.volumeDb !== 0) await call("set_volume_mixer", { trackId: track.id, volumeDb: spec.volumeDb });
    if (spec.pan !== 0) await call("set_pan_mixer", { trackId: track.id, pan: spec.pan });
    const { clip } = await call("create_midi_clip", { trackId: track.id, start: 0, length: BEATS, name: spec.name });
    await call("add_notes", { clipId: clip.id, notes });
    return device.id;
  };

  const sampler = await build("drums", "sampler", drumNotes());
  await call("set_sounds_sampler", {
    deviceId: sampler,
    sounds: [
      { filePath: join(samples, "kick.wav"), rootNote: 36, lowNote: 36, highNote: 36 },
      { filePath: join(samples, "snare.wav"), rootNote: 38, lowNote: 38, highNote: 38 },
      { filePath: join(samples, "hat.wav"), rootNote: 42, lowNote: 42, highNote: 42, gainDb: -4 },
    ],
  });
  await build("bass", "synth", bassNotes());
  await build("chords", "synth", chordNotes());

  await call("save_project", { path: join(dir, M2_MIX_PROJECT.projectFolder) });
  return ids;
}
