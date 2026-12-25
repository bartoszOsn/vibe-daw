// The song shown in the screenshots of the user manual: 16 bars in A minor at 96 BPM, built with the same commands
// an agent or the UI uses. Everything in it comes from built-in devices and a generated recording.
import { writeFileSync } from "node:fs";
import { join } from "node:path";
import type { NoteInput } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";

const RATE = 48000;
export const TEMPO = 96;
const BAR = 4;

/** Mono 16-bit WAV that looks and moves like a sung line: phrases of syllables with breaths between them. */
export function writeVoice(folder: string, bars: number): string {
  const frames = Math.round(((bars * BAR * 60) / TEMPO) * RATE);
  const file = Buffer.alloc(44 + frames * 2);
  file.write("RIFF", 0);
  file.writeUInt32LE(36 + frames * 2, 4);
  file.write("WAVEfmt ", 8);
  file.writeUInt32LE(16, 16);
  file.writeUInt16LE(1, 20);
  file.writeUInt16LE(1, 22);
  file.writeUInt32LE(RATE, 24);
  file.writeUInt32LE(RATE * 2, 28);
  file.writeUInt16LE(2, 32);
  file.writeUInt16LE(16, 34);
  file.write("data", 36);
  file.writeUInt32LE(frames * 2, 40);
  const melody = [69, 72, 71, 69, 67, 69, 64, 64, 65, 69, 67, 65, 64, 62, 64, 64];
  const loudness = [0.6, 0.9, 0.7, 0.5, 0.8, 1, 0.7, 0, 0.5, 0.95, 0.75, 0.6, 0.85, 0.65, 0.9, 0];
  let phase = 0;
  for (let i = 0; i < frames; i += 1) {
    const syllable = ((i / RATE) * TEMPO) / 60;
    const index = Math.floor(syllable) % melody.length;
    const within = syllable % 1;
    const pitch = (melody[index] ?? 69) + 0.25 * Math.sin((2 * Math.PI * 5.5 * i) / RATE);
    phase += (2 * Math.PI * 440 * 2 ** ((pitch - 69) / 12)) / RATE;
    const envelope = Math.min(1, within * 14) * Math.max(0, 1 - within) ** 0.6 * (loudness[index] ?? 0);
    const voice = [1, 0.6, 0.45, 0.2, 0.12].reduce(
      (sum, gain, k) => sum + gain * Math.sin(phase * (k + 1)),
      0,
    );
    file.writeInt16LE(Math.round(9500 * envelope * voice), 44 + i * 2);
  }
  const path = join(folder, "Lead vocal.wav");
  writeFileSync(path, file);
  return path;
}

const CHORDS = [
  { bass: 33, notes: [57, 60, 64, 67] }, // Am7
  { bass: 29, notes: [57, 60, 65, 69] }, // F
  { bass: 36, notes: [55, 60, 64, 67] }, // C
  { bass: 31, notes: [55, 59, 62, 67] }, // G
] as const;

function drumNotes(bars: number): NoteInput[] {
  const notes: NoteInput[] = [];
  for (let bar = 0; bar < bars; bar += 1) {
    const at = bar * BAR;
    for (const beat of [0, 1.5, 2.5])
      notes.push({ pitch: 36, start: at + beat, length: 0.25, velocity: 112 });
    for (const beat of [1, 3]) notes.push({ pitch: 38, start: at + beat, length: 0.25, velocity: 104 });
    for (let step = 0; step < 8; step += 1)
      notes.push({ pitch: 42, start: at + step / 2, length: 0.25, velocity: step % 2 === 0 ? 92 : 62 });
    notes.push({ pitch: 46, start: at + 3.5, length: 0.25, velocity: 80 });
  }
  return notes;
}

function chordNotes(): NoteInput[] {
  return CHORDS.flatMap(({ notes }, bar) =>
    notes.flatMap((pitch, voice) => [
      { pitch, start: bar * BAR, length: 2.5, velocity: 88 - voice * 6 },
      { pitch, start: bar * BAR + 2.5, length: 1.5, velocity: 74 - voice * 5 },
    ]),
  );
}

function bassNotes(): NoteInput[] {
  return CHORDS.flatMap(({ bass }, bar) =>
    [0, 0.75, 1.5, 2.5, 3.25].map((start, index) => ({
      pitch: index === 3 ? bass + 12 : bass,
      start: bar * BAR + start,
      length: 0.5,
      velocity: index === 0 ? 110 : 90,
    })),
  );
}

export const LEAD: readonly NoteInput[] = [
  [76, 0, 1, 100],
  [74, 1, 0.5, 84],
  [72, 1.5, 1.5, 96],
  [69, 3, 1, 78],
  [72, 4, 1, 102],
  [74, 5, 0.5, 86],
  [77, 5.5, 1.5, 108],
  [76, 7, 1, 88],
  [79, 8, 1.5, 112],
  [76, 9.5, 0.5, 80],
  [74, 10, 1, 94],
  [72, 11, 1, 76],
  [74, 12, 1.5, 104],
  [71, 13.5, 0.5, 82],
  [67, 14, 2, 90],
].map(([pitch = 0, start = 0, length = 0, velocity = 0]) => ({ pitch, start, length, velocity }));

export interface DemoSong {
  drums: string;
  bass: string;
  chords: string;
  lead: string;
  vocal: string;
  reverb: string;
  delay: string;
  leadClip: string;
  vocalClip: string;
  drumLoop: string;
}

async function preset(agent: EngineClient, deviceId: string, wanted: RegExp): Promise<void> {
  const { presets } = await agent.call("device.listPresets", { deviceId });
  const found = presets.find(({ name }) => wanted.test(name));
  if (found === undefined)
    throw new Error(`no preset ${String(wanted)} in ${presets.map((p) => p.name).join(", ")}`);
  await agent.call("device.loadPreset", { deviceId, presetId: found.id });
}

/** Builds the song in the open (new) project. `folder` gets the generated recording. */
export async function buildDemoSong(agent: EngineClient, folder: string): Promise<DemoSong> {
  await agent.call("transport.setTempo", { tempoBpm: TEMPO });
  const track = async (kind: "midi" | "audio" | "return", name: string, color: string): Promise<string> => {
    const created = await agent.call("track.create", { kind, name });
    await agent.call("track.setColor", { trackId: created.track.id, color });
    return created.track.id;
  };
  const drums = await track("midi", "Drums", "#FF8A3D");
  const bass = await track("midi", "Bass", "#4FB3BF");
  const chords = await track("midi", "Chords", "#9C7BE0");
  const lead = await track("midi", "Lead", "#F2C14E");
  const vocal = await track("audio", "Vocal", "#E76F8A");
  const reverb = await track("return", "Reverb", "#7FA6C9");
  const delay = await track("return", "Delay", "#8FBF7F");

  const instrument = async (trackId: string, pluginId: string, wanted: RegExp): Promise<void> => {
    const { device } = await agent.call("device.addInstrument", { trackId, pluginId });
    await preset(agent, device.id, wanted);
  };
  await instrument(drums, "drumSynth", /./);
  await instrument(bass, "synth", /bass/i);
  await instrument(chords, "synth", /pad|keys|string/i);
  await instrument(lead, "synth", /lead|pluck/i);

  const clip = async (
    trackId: string,
    name: string,
    start: number,
    length: number,
    notes: readonly NoteInput[],
  ): Promise<string> => {
    const { clip: created } = await agent.call("clip.createMidi", { trackId, start, length });
    await agent.call("clip.update", { clipId: created.id, name });
    await agent.call("notes.add", { clipId: created.id, notes: [...notes] });
    return created.id;
  };
  const drumLoop = await clip(drums, "Beat", 0, BAR, drumNotes(1));
  await agent.call("clip.setLoop", { clipId: drumLoop, enabled: true });
  await agent.call("clip.resize", { clipId: drumLoop, length: 16 * BAR });
  for (const start of [4, 8, 12]) await clip(bass, "Bassline", start * BAR, 4 * BAR, bassNotes());
  for (const start of [0, 4, 8, 12]) await clip(chords, "Am F C G", start * BAR, 4 * BAR, chordNotes());
  const leadClip = await clip(lead, "Hook", 4 * BAR, 4 * BAR, LEAD);
  await clip(lead, "Hook", 12 * BAR, 4 * BAR, LEAD);
  const voice = writeVoice(folder, 8);
  const { clip: sung } = await agent.call("clip.importAudio", {
    trackId: vocal,
    filePath: voice,
    start: 8 * BAR,
  });
  await agent.call("clip.setFades", { clipId: sung.id, fadeIn: 1, fadeOut: 4 });

  const mix: [string, number, number][] = [
    [drums, -6, 0],
    [bass, -9, 0],
    [chords, -15, -0.25],
    [lead, -13, 0.3],
    [vocal, -8, 0],
    [reverb, -6, 0],
    [delay, -10, 0],
    ["master", -3, 0],
  ];
  for (const [trackId, volumeDb, pan] of mix) {
    await agent.call("mixer.setVolume", { trackId, volumeDb });
    await agent.call("mixer.setPan", { trackId, pan });
  }
  const sends: [string, string, number][] = [
    [chords, reverb, -12],
    [lead, reverb, -15],
    [vocal, reverb, -9],
    [lead, delay, -12],
    [vocal, delay, -18],
  ];
  for (const [trackId, returnTrackId, levelDb] of sends)
    await agent.call("send.add", { trackId, returnTrackId, levelDb });
  await agent.call("transport.setLoop", { enabled: true, start: 4 * BAR, length: 4 * BAR });
  return { drums, bass, chords, lead, vocal, reverb, delay, leadClip, vocalClip: sung.id, drumLoop };
}
