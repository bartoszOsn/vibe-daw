// T-057: the M2 integration scenario. A scripted MCP client builds a small mix only through MCP tools (real MCP
// server process dist/main.js -> real headless engine on port 0): a built-in synth track with an EQ, a sampler
// drum track with a compressor, a VST3 test-synth track with a factory preset and the VST3 test gain effect, a
// reverb return fed by sends, pans, track and master volumes and parameter changes. It then checks
//  - the resulting `get_project` snapshot (plus notes, device parameters, presets and sampler sounds) against a
//    stored fixture with ids normalized (AC1),
//  - a `render_project` of the mix: the WAV's peak and RMS per channel against a stored fixture within 0.1 dB (AC2),
//  - `list_plugins` after the scan: every built-in plus the scanned test plugins (AC3).
//
// Determinism: all inputs are fixed (notes, generated sample files without randomness, fixed parameters), the
// render is offline (ADR-012/035) and every device is deterministic DSP, so repeated runs give the same audio.
//
// Fixtures: test/fixtures/m2-scenario.json (normalized state) and test/fixtures/m2-scenario-render.json
// (render levels). To update them after an intended change of the engine or the scenario, run from the repo root:
//
//   VIBE_UPDATE_GOLDENS=1 pnpm --filter @vibe-daw/mcp-server exec vitest run test/m2Scenario.integration.test.ts
//
// then review `git diff mcp-server/test/fixtures/m2-scenario*.json` and explain the change in the task report
// (same rule as the golden renders). Without the variable the tests only compare and never write.
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { format, resolveConfig } from "prettier";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { engineBinary, mcpServerDir, startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";
import { pcm16Wav, readWav, toDb } from "./wav.js";

const fixturePath = join(mcpServerDir, "test", "fixtures", "m2-scenario.json");
const renderFixturePath = join(mcpServerDir, "test", "fixtures", "m2-scenario-render.json");
const updateFixture = process.env["VIBE_UPDATE_GOLDENS"] === "1";

const TEMPO_BPM = 120;
const SAMPLE_RATE = 48000;
/** Song = beat 0 to the end of the last clip (ADR-035): 8 beats at 120 BPM = 4 s. */
const SONG_BEATS = 8;
const LEVEL_TOLERANCE_DB = 0.1;

/** Built-in devices in plugins.list order (ADR-071: synth, sampler, then the effects). */
const BUILT_INS = ["synth", "sampler", "drumSynth", "eq", "compressor", "reverb", "delay", "chorus", "filter"];

interface Clip {
  id: string;
  trackId: string;
  kind: "midi" | "audio";
  start: number;
  length: number;
  audioFile?: string;
  notesHash?: string;
}
interface Device {
  id: string;
  kind: string;
  pluginId: string;
  name: string;
  soundsHash?: string;
}
interface Send {
  returnTrackId: string;
}
interface Track {
  id: string;
  kind: string;
  clips: Clip[];
  devices: Device[];
  sends: Send[];
}
interface Project {
  tempoBpm: number;
  tracks: Track[];
  master: { id: string; devices: Device[] };
  path?: string;
  audioFolder?: string;
}
interface Note {
  id: string;
  pitch: number;
  start: number;
  length: number;
}
interface DeviceParameter {
  id: string;
  name: string;
  normalized: number;
  value?: number;
  minValue?: number;
  maxValue?: number;
  defaultNormalized?: number;
  type?: string;
  choices?: string[];
  defaultValue?: number;
}
interface DevicePreset {
  id: string;
  name: string;
  kind: string;
}
interface SamplerSound {
  audioFile: string;
  name: string;
}
interface PluginInfo {
  id: string;
  name: string;
  vendor: string;
  format: string;
  category: string;
  builtIn: boolean;
  path?: string;
}

/** Everything the fixture of AC1 compares: project.get plus the state project.get does not include. */
interface Snapshot {
  project: Project;
  notes: Record<string, Note[]>;
  parameters: Record<string, DeviceParameter[]>;
  presets: Record<string, DevicePreset[]>;
  samplerSounds: Record<string, SamplerSound[]>;
}

interface RenderLevels {
  lengthSamples: number;
  sampleRate: number;
  channels: { peakDb: number; rmsDb: number }[];
}

function textOf(result: CallToolResult): string {
  const first = result.content[0];
  if (first?.type !== "text") throw new Error(`expected text content, got ${JSON.stringify(result.content)}`);
  return first.text;
}

/** Calls a tool, expects success and returns the parsed JSON result. */
async function call<T = unknown>(session: McpSession, name: string, args: Record<string, unknown> = {}): Promise<T> {
  const result = (await session.client.callTool({ name, arguments: args })) as CallToolResult;
  expect(result.isError ?? false, `${name}: ${textOf(result)}`).toBe(false);
  return JSON.parse(textOf(result)) as T;
}

/** The test VST3 folder of the build the engine binary belongs to (single-config Debug build, T-038). */
function testPluginsDir(): string {
  return (
    process.env["VIBE_TEST_PLUGINS_DIR"] ?? join(dirname(dirname(engineBinary())), "test-plugins", "Debug", "VST3")
  );
}

// ---------------------------------------------------------------------------------------------------------
// Test data: deterministic drum samples (no randomness), 48 kHz mono 16-bit.

/** A kick: a 55 Hz -> 45 Hz sine with an exponential decay, 0.4 s. */
function kickWav(): Buffer {
  const frames = Math.round(0.4 * SAMPLE_RATE);
  let phase = 0;
  const samples = Array.from({ length: frames }, (_, i) => {
    const t = i / SAMPLE_RATE;
    phase += (2 * Math.PI * (45 + 10 * Math.exp(-t * 20))) / SAMPLE_RATE;
    return 0.9 * Math.exp(-t * 8) * Math.sin(phase);
  });
  return pcm16Wav(frames, SAMPLE_RATE, [(i) => samples[i] ?? 0]);
}

/** A hi-hat-like click: a sum of inharmonic high sines with a fast decay, 0.15 s. */
function hatWav(): Buffer {
  const frames = Math.round(0.15 * SAMPLE_RATE);
  const partials = [3150, 4710, 6330, 8170, 9920];
  return pcm16Wav(frames, SAMPLE_RATE, [
    (i) => {
      const t = i / SAMPLE_RATE;
      const sum = partials.reduce((acc, f) => acc + Math.sin(2 * Math.PI * f * t), 0);
      return (0.5 * Math.exp(-t * 40) * sum) / partials.length;
    },
  ]);
}

// ---------------------------------------------------------------------------------------------------------
// Normalizer

/** Rounds to 6 significant digits, so a last-bit float difference never fails the fixture. */
const round6 = (value: number): number => Number(value.toPrecision(6));

/**
 * Makes a snapshot comparable across runs (same rules as the T-036 fixture):
 *  - every id (track, clip, device, incl. master devices) becomes "<kind>:<n>" in order of first appearance
 *    (tracks top to bottom with their clips and devices, then the master's devices), and every reference to an
 *    id (clip.trackId, send.returnTrackId, keys of notes/parameters/presets/samplerSounds) uses the same
 *    placeholder; "master" stays "master";
 *  - `notesHash` becomes "<notesHash:n>", `soundsHash` of a sampler "<soundsHash:n>" (T-147) and audio file hashes "audio/<sha256:n>.<ext>" (numbered by distinct
 *    value, so equal stays equal);
 *  - `path` (the project folder in a temp dir) has `projectDir` replaced by "<projectDir>";
 *  - the numbers of device parameters are rounded to 6 significant digits.
 * Plugin catalogue ids (e.g. "vst3:1a2b3c4d") are derived from the plugin's class id and stay as they are.
 */
function normalizeSnapshot(snapshot: Snapshot, projectDir: string): unknown {
  const counters = new Map<string, number>();
  const placeholder = (kind: string, value: string, table: Map<string, string>): string => {
    let name = table.get(value);
    if (name === undefined) {
      const n = (counters.get(kind) ?? 0) + 1;
      counters.set(kind, n);
      name = `<${kind}:${n}>`;
      table.set(value, name);
    }
    return name;
  };
  const ids = new Map<string, string>([["master", "master"]]);
  const hashes = new Map<string, string>();
  const audioHashes = new Map<string, string>();

  for (const track of snapshot.project.tracks) {
    placeholder("track", track.id, ids);
    for (const clip of track.clips) placeholder("clip", clip.id, ids);
    for (const device of track.devices) placeholder("device", device.id, ids);
  }
  for (const device of snapshot.project.master.devices) placeholder("device", device.id, ids);
  const idOf = (value: string): string => {
    const name = ids.get(value);
    if (name === undefined) throw new Error(`id ${value} is referenced but not defined in the snapshot`);
    return name;
  };
  const audioFileOf = (audioFile: string): string => {
    const match = /^audio\/([0-9a-f]{64})\.(wav|aiff|flac)$/.exec(audioFile);
    if (!match?.[1]) throw new Error(`unexpected audioFile ${audioFile}`);
    return `audio/${placeholder("sha256", match[1], audioHashes)}.${match[2]}`;
  };
  const byId = <T>(record: Record<string, T>, map: (value: T) => T = (value) => value): Record<string, T> =>
    Object.fromEntries(
      Object.entries(record)
        .map(([id, value]) => [idOf(id), map(value)] as const)
        .sort(([a], [b]) => a.localeCompare(b, "en", { numeric: true })),
    );

  const project = structuredClone(snapshot.project);
  if (project.path !== undefined) {
    if (!project.path.startsWith(projectDir)) throw new Error(`project path ${project.path} not in ${projectDir}`);
    expect(project.audioFolder).toBe(join(project.path, "audio")); // T-210
    project.path = `<projectDir>${project.path.slice(projectDir.length).replaceAll("\\", "/")}`;
  }
  delete project.audioFolder; // the folder in `path` (checked above) or a temporary one
  for (const device of project.master.devices) device.id = idOf(device.id);
  for (const track of project.tracks) {
    track.id = idOf(track.id);
    for (const device of track.devices) {
      device.id = idOf(device.id);
      if (device.soundsHash !== undefined) device.soundsHash = placeholder("soundsHash", device.soundsHash, hashes);
    }
    for (const send of track.sends) send.returnTrackId = idOf(send.returnTrackId);
    for (const clip of track.clips) {
      clip.id = idOf(clip.id);
      clip.trackId = idOf(clip.trackId);
      if (clip.notesHash !== undefined) clip.notesHash = placeholder("notesHash", clip.notesHash, hashes);
      if (clip.audioFile !== undefined) clip.audioFile = audioFileOf(clip.audioFile);
    }
  }
  const roundParameter = (parameter: DeviceParameter): DeviceParameter => {
    const rounded = { ...parameter, normalized: round6(parameter.normalized) };
    for (const key of ["value", "minValue", "maxValue", "defaultNormalized", "defaultValue"] as const) {
      const value = parameter[key];
      if (value !== undefined) rounded[key] = round6(value);
    }
    return rounded;
  };
  return {
    project,
    notes: byId(snapshot.notes),
    parameters: byId(snapshot.parameters, (parameters) => parameters.map(roundParameter)),
    presets: byId(snapshot.presets),
    samplerSounds: byId(snapshot.samplerSounds, (sounds) =>
      sounds.map((sound) => ({ ...sound, audioFile: audioFileOf(sound.audioFile) })),
    ),
  };
}

async function writeFixture(path: string, value: unknown): Promise<void> {
  const options = (await resolveConfig(path)) ?? {};
  writeFileSync(path, await format(JSON.stringify(value), { ...options, parser: "json" }));
}

// ---------------------------------------------------------------------------------------------------------

describe("T-057 M2 scenario: a small mix built only through MCP tools", () => {
  let engine: RunningEngine | undefined;
  let session: McpSession | undefined;
  let workDir = "";
  let project: Project | undefined;

  const mcp = (): McpSession => {
    if (!session) throw new Error("MCP session not started");
    return session;
  };
  const built = (): Project => {
    if (!project) throw new Error("the scenario did not run");
    return project;
  };

  beforeAll(async () => {
    workDir = mkdtempSync(join(tmpdir(), "vibe-t057-"));
    engine = await startEngine(); // --headless --port 0, isolated HOME (no user presets or plugins)
    session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });

    // The script. Every step is an MCP tool call; nothing talks to the engine directly.
    const scan = await call<{ complete: boolean; failed: unknown[] }>(mcp(), "scan_plugins", {
      paths: [testPluginsDir()],
    });
    expect(scan).toMatchObject({ complete: true, failed: [] });
    const catalogue = (await call<{ plugins: PluginInfo[] }>(mcp(), "list_plugins")).plugins;
    const catalogueId = (name: string): string => {
      const id = catalogue.find((plugin) => plugin.name === name)?.id;
      if (id === undefined) throw new Error(`${name} is not in list_plugins`);
      return id;
    };

    await call(mcp(), "new_project", { tempoBpm: TEMPO_BPM });

    const createTrack = async (kind: string, name: string): Promise<string> =>
      (await call<{ track: { id: string } }>(mcp(), "create_track", { kind, name })).track.id;
    const addEffect = async (trackId: string, pluginId: string): Promise<string> =>
      (await call<{ device: { id: string } }>(mcp(), "add_effect_device", { trackId, pluginId })).device.id;
    const addInstrument = async (trackId: string, pluginId: string): Promise<string> =>
      (await call<{ device: { id: string } }>(mcp(), "add_instrument_device", { trackId, pluginId })).device.id;
    const setParameters = async (deviceId: string, values: Record<string, number>): Promise<void> => {
      for (const [parameterId, value] of Object.entries(values))
        await call(mcp(), "set_parameter_device", { deviceId, parameterId, value });
    };
    const midiClip = async (trackId: string, name: string, notes: Record<string, number>[]): Promise<void> => {
      const clip = (
        await call<{ clip: Clip }>(mcp(), "create_midi_clip", { trackId, start: 0, length: SONG_BEATS, name })
      ).clip;
      await call(mcp(), "add_notes", { clipId: clip.id, notes });
    };

    // Lead: built-in synth (level -6 dB) -> EQ (mid boost, high cut), panned left, fader -2 dB.
    const lead = await createTrack("midi", "Lead");
    const leadSynth = await addInstrument(lead, "synth");
    await setParameters(leadSynth, { level: -6 });
    const leadEq = await addEffect(lead, "eq");
    await setParameters(leadEq, { mid1Freq: 1200, mid1Gain: 4, highShelfGain: -6 });
    await call(mcp(), "set_pan_mixer", { trackId: lead, pan: -0.3 });
    await call(mcp(), "set_volume_mixer", { trackId: lead, volumeDb: -2 });
    await midiClip(
      lead,
      "Melody",
      [72, 74, 76, 79, 77, 76, 74, 72].map((pitch, i) => ({ pitch, start: i, length: 0.75, velocity: 96 })),
    );

    // Drums: sampler with a kick (C1) and a hat (F#1), -> compressor.
    const drums = await createTrack("midi", "Drums");
    const sampler = await addInstrument(drums, "sampler");
    const kickPath = join(workDir, "kick.wav");
    const hatPath = join(workDir, "hat.wav");
    writeFileSync(kickPath, kickWav());
    writeFileSync(hatPath, hatWav());
    await call(mcp(), "set_sounds_sampler", {
      deviceId: sampler,
      sounds: [
        { filePath: kickPath, rootNote: 36, lowNote: 36, highNote: 36 },
        { filePath: hatPath, rootNote: 42, lowNote: 42, highNote: 42, gainDb: -4 },
      ],
    });
    const compressor = await addEffect(drums, "compressor");
    await setParameters(compressor, { threshold: -24, ratio: 4, attack: 5, release: 120, makeup: 3 });
    await midiClip(drums, "Beat", [
      ...[0, 2, 4, 6].map((start) => ({ pitch: 36, start, length: 0.25, velocity: 120 })),
      ...Array.from({ length: 16 }, (_, i) => ({
        pitch: 42,
        start: i * 0.5,
        length: 0.125,
        velocity: 70 + (i % 2) * 30,
      })),
    ]);

    // Pad: VST3 test synth with its "Quiet" factory preset -> VST3 test gain (+3 dB), panned right.
    const pad = await createTrack("midi", "Pad");
    const padSynth = await addInstrument(pad, catalogueId("VibeTestSynth"));
    const presets = await call<{ presets: DevicePreset[] }>(mcp(), "list_presets_device", { deviceId: padSynth });
    expect(presets.presets.map((p) => p.id)).toContain("program:1");
    await call(mcp(), "load_preset_device", { deviceId: padSynth, presetId: "program:1" });
    const padGain = await addEffect(pad, catalogueId("VibeTestGain"));
    const gainParameter = (
      await call<{ parameters: DeviceParameter[] }>(mcp(), "list_parameters_device", { deviceId: padGain })
    ).parameters.find((p) => p.name.toLowerCase().includes("gain"));
    if (!gainParameter) throw new Error("VibeTestGain has no gain parameter");
    // gainDb is linear from -60 to +12 dB (ADR-054): normalized 0.875 = +3 dB exactly.
    await call(mcp(), "set_parameter_device", { deviceId: padGain, parameterId: gainParameter.id, normalized: 0.875 });
    await call(mcp(), "set_pan_mixer", { trackId: pad, pan: 0.4 });
    await midiClip(
      pad,
      "Chords",
      [60, 64, 67].flatMap((pitch) => [
        { pitch, start: 0, length: 4, velocity: 100 },
        { pitch: pitch + 5, start: 4, length: 4, velocity: 100 },
      ]),
    );

    // Reverb return (fully wet) fed by post-fader sends from Lead and Pad and a pre-fader send from Drums.
    const reverbReturn = await createTrack("return", "Reverb");
    const reverb = await addEffect(reverbReturn, "reverb");
    await setParameters(reverb, { size: 70, damping: 40, mix: 100 });
    await call(mcp(), "add_send", { trackId: lead, returnTrackId: reverbReturn, levelDb: -12 });
    await call(mcp(), "add_send", { trackId: pad, returnTrackId: reverbReturn, levelDb: -8 });
    await call(mcp(), "add_send", { trackId: drums, returnTrackId: reverbReturn, levelDb: -18, preFader: true });
    await call(mcp(), "set_volume_mixer", { trackId: reverbReturn, volumeDb: -3 });

    await call(mcp(), "set_volume_mixer", { trackId: "master", volumeDb: -1.5 });
    await call(mcp(), "save_project", { path: join(workDir, "mix.vibe") });

    project = await call<Project>(mcp(), "get_project");
  });

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-057 AC1 the resulting get_project matches the stored fixture (ids normalized)", async () => {
    const snapshot: Snapshot = { project: built(), notes: {}, parameters: {}, presets: {}, samplerSounds: {} };
    const devices = [...built().tracks.flatMap((track) => track.devices), ...built().master.devices];
    for (const track of built().tracks)
      for (const clip of track.clips)
        if (clip.kind === "midi")
          snapshot.notes[clip.id] = (await call<{ notes: Note[] }>(mcp(), "list_notes", { clipId: clip.id })).notes;
    for (const device of devices) {
      snapshot.parameters[device.id] = (
        await call<{ parameters: DeviceParameter[] }>(mcp(), "list_parameters_device", { deviceId: device.id })
      ).parameters;
      if (device.kind === "vst3")
        snapshot.presets[device.id] = (
          await call<{ presets: DevicePreset[] }>(mcp(), "list_presets_device", { deviceId: device.id })
        ).presets;
      if (device.pluginId === "sampler")
        snapshot.samplerSounds[device.id] = (
          await call<{ sounds: SamplerSound[] }>(mcp(), "get_sounds_sampler", { deviceId: device.id })
        ).sounds;
    }
    const actual = normalizeSnapshot(snapshot, workDir);

    if (updateFixture) await writeFixture(fixturePath, actual);
    const expected: unknown = JSON.parse(readFileSync(fixturePath, "utf8"));
    expect(actual).toEqual(expected);
  });

  it("T-057 AC2 render_project writes a WAV whose peak/RMS match the fixture within 0.1 dB", async () => {
    const path = join(workDir, "mix.wav");
    const result = await call<{ path: string; lengthSamples: number; sampleRate: number; peakDb: number }>(
      mcp(),
      "render_project",
      { path, sampleRate: SAMPLE_RATE },
    );
    expect(result.path).toBe(path);

    const wav = readWav(path);
    expect(wav.channels).toBe(2);
    expect(wav.sampleRate).toBe(SAMPLE_RATE);
    expect(wav.frames).toBe(result.lengthSamples);
    expect(Math.abs(toDb(wav.peak) - result.peakDb)).toBeLessThan(0.01);
    const actual: RenderLevels = {
      lengthSamples: wav.frames,
      sampleRate: wav.sampleRate,
      // Stored with 0.001 dB resolution; the comparison tolerance is 0.1 dB.
      channels: wav.levels.map(({ peak, rms }) => ({
        peakDb: Math.round(toDb(peak) * 1000) / 1000,
        rmsDb: Math.round(toDb(rms) * 1000) / 1000,
      })),
    };

    if (updateFixture) await writeFixture(renderFixturePath, actual);
    const expected = JSON.parse(readFileSync(renderFixturePath, "utf8")) as RenderLevels;
    expect(actual.lengthSamples).toBe(expected.lengthSamples);
    expect(expected.lengthSamples).toBe((SONG_BEATS * 60 * SAMPLE_RATE) / TEMPO_BPM); // 4 s
    expect(actual.sampleRate).toBe(expected.sampleRate);
    expect(actual.channels).toHaveLength(expected.channels.length);
    expected.channels.forEach((channel, c) => {
      const got = actual.channels[c];
      // The mix is clearly audible on both channels (guards against a fixture recorded from silence).
      expect(channel.peakDb).toBeGreaterThan(-20);
      expect(channel.rmsDb).toBeGreaterThan(-40);
      expect(Math.abs((got?.peakDb ?? -Infinity) - channel.peakDb), `peak of channel ${c}`).toBeLessThanOrEqual(
        LEVEL_TOLERANCE_DB,
      );
      expect(Math.abs((got?.rmsDb ?? -Infinity) - channel.rmsDb), `RMS of channel ${c}`).toBeLessThanOrEqual(
        LEVEL_TOLERANCE_DB,
      );
    });

    // Rendering changes nothing in the project.
    expect(await call(mcp(), "get_project")).toEqual(built());
  });

  it("T-057 AC3 list_plugins includes every built-in and the scanned test plugins", async () => {
    // The catalogue as listed at the end of the session (the scan happened at its start).
    const catalogue = (await call<{ plugins: PluginInfo[] }>(mcp(), "list_plugins")).plugins;
    const builtIns = catalogue.filter((plugin) => plugin.builtIn);
    expect(builtIns.map((plugin) => plugin.id)).toEqual(BUILT_INS);
    for (const plugin of builtIns) expect(plugin).toMatchObject({ format: "builtin", vendor: "Vibe DAW" });
    // Built-ins come first in the catalogue.
    expect(catalogue.slice(0, BUILT_INS.length)).toEqual(builtIns);

    const scanned = catalogue.filter((plugin) => !plugin.builtIn);
    expect(scanned.map((plugin) => plugin.name)).toEqual(["VibeTestGain", "VibeTestSynth"]);
    expect(scanned.find((p) => p.name === "VibeTestSynth")).toMatchObject({ format: "vst3", category: "instrument" });
    expect(scanned.find((p) => p.name === "VibeTestGain")).toMatchObject({ format: "vst3", category: "effect" });
    for (const plugin of scanned) {
      expect(plugin.id).toMatch(/^vst3:[0-9a-f]{8}$/);
      expect(plugin.path?.startsWith(testPluginsDir())).toBe(true);
    }
  });
});
