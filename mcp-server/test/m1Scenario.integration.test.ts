// T-036: the M1 integration scenario. A scripted MCP client builds a short song only through MCP tools
// (real MCP server process dist/main.js -> real headless engine on port 0), then checks the resulting
// `get_project` snapshot against a stored fixture, renders the song with `render_project` and reads the WAV.
//
// Fixture: test/fixtures/m1-scenario.json = { project: <normalized get_project>, notes: { <clip>: notes } }.
// Ids, the project folder and hashes vary between runs, so `normalizeSnapshot` replaces them with stable
// placeholders (see its comment). To update the fixture after an intended change of the engine or the
// scenario, run from the repo root:
//
//   VIBE_UPDATE_GOLDENS=1 pnpm --filter @vibe-daw/mcp-server exec vitest run test/m1Scenario.integration.test.ts
//
// then review `git diff mcp-server/test/fixtures/m1-scenario.json` and explain the change in the task report
// (same rule as the golden renders). Without the variable the test only compares and never writes.
import { mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { format, resolveConfig } from "prettier";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { toolNameForCommand } from "../src/tools.js";
import {
  closedPort,
  mcpServerDir,
  repoRoot,
  startEngine,
  startMcp,
  type McpSession,
  type RunningEngine,
} from "./helpers.js";

const fixturePath = join(mcpServerDir, "test", "fixtures", "m1-scenario.json");
const updateFixture = process.env["VIBE_UPDATE_GOLDENS"] === "1";

const TEMPO_BPM = 96;
const SAMPLE_RATE = 48000;
/** Imported audio: 1.25 s = exactly 2 beats at 96 BPM. */
const AUDIO_SECONDS = 1.25;

interface Clip {
  id: string;
  trackId: string;
  kind: "midi" | "audio";
  start: number;
  length: number;
  audioFile?: string;
  notesHash?: string;
}
interface Track {
  id: string;
  kind: string;
  clips: Clip[];
  devices: { id: string }[];
}
interface Project {
  tempoBpm: number;
  tracks: Track[];
  path?: string;
}
interface Note {
  id: string;
  pitch: number;
  start: number;
  length: number;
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

// ---------------------------------------------------------------------------------------------------------
// Test data

/** 16-bit PCM stereo WAV: a 440 Hz sine at -6 dBFS (deterministic content, so its SHA-256 is stable too). */
function sineWav(seconds: number, sampleRate: number): Buffer {
  const frames = Math.round(seconds * sampleRate);
  const channels = 2;
  const dataBytes = frames * channels * 2;
  const wav = Buffer.alloc(44 + dataBytes);
  wav.write("RIFF", 0, "ascii");
  wav.writeUInt32LE(36 + dataBytes, 4);
  wav.write("WAVE", 8, "ascii");
  wav.write("fmt ", 12, "ascii");
  wav.writeUInt32LE(16, 16);
  wav.writeUInt16LE(1, 20); // PCM
  wav.writeUInt16LE(channels, 22);
  wav.writeUInt32LE(sampleRate, 24);
  wav.writeUInt32LE(sampleRate * channels * 2, 28);
  wav.writeUInt16LE(channels * 2, 32);
  wav.writeUInt16LE(16, 34);
  wav.write("data", 36, "ascii");
  wav.writeUInt32LE(dataBytes, 40);
  for (let i = 0; i < frames; ++i) {
    const value = Math.round(0.5 * 32767 * Math.sin((2 * Math.PI * 440 * i) / sampleRate));
    for (let c = 0; c < channels; ++c) wav.writeInt16LE(value, 44 + (i * channels + c) * 2);
  }
  return wav;
}

interface WavInfo {
  formatTag: number;
  channels: number;
  sampleRate: number;
  bitsPerSample: number;
  frames: number;
  peak: number;
}

/** Reads a RIFF/WAVE file (PCM 16/24/32 or IEEE float 32, WAVE_FORMAT_EXTENSIBLE included). */
function readWav(path: string): WavInfo {
  const file = readFileSync(path);
  if (file.toString("ascii", 0, 4) !== "RIFF" || file.toString("ascii", 8, 12) !== "WAVE")
    throw new Error(`${path} is not a RIFF/WAVE file`);
  let fmt: Omit<WavInfo, "frames" | "peak"> | undefined;
  let data: Buffer | undefined;
  for (let offset = 12; offset + 8 <= file.length;) {
    const id = file.toString("ascii", offset, offset + 4);
    const size = file.readUInt32LE(offset + 4);
    const body = file.subarray(offset + 8, offset + 8 + size);
    if (id === "fmt ") {
      let formatTag = body.readUInt16LE(0);
      // WAVE_FORMAT_EXTENSIBLE: the real format is the first two bytes of the sub-format GUID.
      if (formatTag === 0xfffe) formatTag = body.readUInt16LE(24);
      fmt = {
        formatTag,
        channels: body.readUInt16LE(2),
        sampleRate: body.readUInt32LE(4),
        bitsPerSample: body.readUInt16LE(14),
      };
    } else if (id === "data") {
      data = body;
    }
    offset += 8 + size + (size % 2); // chunks are padded to an even size
  }
  if (!fmt || !data) throw new Error(`${path} has no fmt or data chunk`);
  const bytesPerSample = fmt.bitsPerSample / 8;
  const samples = Math.floor(data.length / bytesPerSample);
  let peak = 0;
  for (let i = 0; i < samples; ++i) {
    const at = i * bytesPerSample;
    let value: number;
    if (fmt.formatTag === 3 && fmt.bitsPerSample === 32) value = data.readFloatLE(at);
    else if (fmt.formatTag === 1 && fmt.bitsPerSample === 16) value = data.readInt16LE(at) / 32768;
    else if (fmt.formatTag === 1 && fmt.bitsPerSample === 24) value = data.readIntLE(at, 3) / 8388608;
    else if (fmt.formatTag === 1 && fmt.bitsPerSample === 32) value = data.readInt32LE(at) / 2147483648;
    else throw new Error(`unsupported WAV format ${fmt.formatTag}/${fmt.bitsPerSample} bit`);
    peak = Math.max(peak, Math.abs(value));
  }
  return { ...fmt, frames: samples / fmt.channels, peak };
}

// ---------------------------------------------------------------------------------------------------------
// Normalizer

/**
 * Makes a `get_project` snapshot (plus notes per clip) comparable across runs:
 *  - every id (track, clip, device) becomes "<kind>:<n>" in order of first appearance in the snapshot
 *    (tracks top to bottom, then each track's clips and devices), and references to an id (clip.trackId,
 *    keys of `notes`) use the same placeholder, so the structure "this clip is on that track" is kept;
 *  - note ids stay as they are: they are deterministic per clip (n1, n2, ..., ADR-026/033);
 *  - `notesHash` becomes "<notesHash:n>" numbered by distinct value, so equal hashes stay equal (a
 *    duplicated clip must have the same hash as its source) and different ones stay different;
 *  - `audioFile` must be "audio/<64 hex>.<ext>" and becomes "audio/<sha256:n>.<ext>" (numbered likewise);
 *  - `path` (the project folder in a temp dir) must start with `projectDir` and has it replaced by
 *    "<projectDir>".
 * Everything else (names, kinds, beats, colors, tempo, loop, ...) is kept exactly.
 */
function normalizeSnapshot(snapshot: { project: Project; notes: Record<string, Note[]> }, projectDir: string): unknown {
  const ids = new Map<string, string>();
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
  const hashes = new Map<string, string>();
  const audioHashes = new Map<string, string>();

  // First pass assigns ids in a fixed order, so placeholders do not depend on key order in the JSON.
  for (const track of snapshot.project.tracks) {
    placeholder("track", track.id, ids);
    for (const clip of track.clips) placeholder("clip", clip.id, ids);
    for (const device of track.devices) placeholder("device", device.id, ids);
  }
  const idOf = (value: string): string => {
    const name = ids.get(value);
    if (name === undefined) throw new Error(`id ${value} is referenced but not defined in the snapshot`);
    return name;
  };

  const project = structuredClone(snapshot.project) as Project & Record<string, unknown>;
  if (project.path !== undefined) {
    if (!project.path.startsWith(projectDir)) throw new Error(`project path ${project.path} not in ${projectDir}`);
    project.path = `<projectDir>${project.path.slice(projectDir.length).replaceAll("\\", "/")}`;
  }
  for (const track of project.tracks) {
    track.id = idOf(track.id);
    for (const device of track.devices) device.id = idOf(device.id);
    for (const clip of track.clips) {
      clip.id = idOf(clip.id);
      clip.trackId = idOf(clip.trackId);
      if (clip.notesHash !== undefined) clip.notesHash = placeholder("notesHash", clip.notesHash, hashes);
      if (clip.audioFile !== undefined) {
        const match = /^audio\/([0-9a-f]{64})\.(wav|aiff|flac)$/.exec(clip.audioFile);
        if (!match?.[1]) throw new Error(`unexpected audioFile ${clip.audioFile}`);
        clip.audioFile = `audio/${placeholder("sha256", match[1], audioHashes)}.${match[2]}`;
      }
    }
  }
  const notes = Object.fromEntries(
    Object.entries(snapshot.notes)
      .map(([clipId, clipNotes]) => [idOf(clipId), clipNotes] as const)
      .sort(([a], [b]) => a.localeCompare(b, "en", { numeric: true })),
  );
  return { project, notes };
}

async function writeFixture(value: unknown): Promise<void> {
  const options = (await resolveConfig(fixturePath)) ?? {};
  writeFileSync(fixturePath, await format(JSON.stringify(value), { ...options, parser: "json" }));
}

// ---------------------------------------------------------------------------------------------------------

describe("T-036 M1 scenario: a short song built only through MCP tools", () => {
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
    workDir = mkdtempSync(join(tmpdir(), "vibe-t036-"));
    engine = await startEngine(); // --headless --port 0
    session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });

    // The script. Every step is an MCP tool call; nothing talks to the engine directly.
    await call(mcp(), "new_project", { tempoBpm: 120 });
    await call(mcp(), "set_tempo_transport", { tempoBpm: TEMPO_BPM });
    await call(mcp(), "set_time_signature_transport", { numerator: 4, denominator: 4 });

    const bass = (await call<{ track: { id: string } }>(mcp(), "create_track", { kind: "midi", name: "Bass" })).track;
    const keys = (await call<{ track: { id: string } }>(mcp(), "create_track", { kind: "midi", name: "Keys" })).track;
    const drums = (await call<{ track: { id: string } }>(mcp(), "create_track", { kind: "audio", name: "Drums" }))
      .track;
    await call(mcp(), "add_instrument_device", { trackId: bass.id, kind: "builtin", pluginId: "synth" });
    await call(mcp(), "add_instrument_device", { trackId: keys.id });

    // Bass: one bar of slightly late/early eighths, quantized to the 1/8 grid, then duplicated to bar 2.
    const bassClip = (
      await call<{ clip: Clip }>(mcp(), "create_midi_clip", { trackId: bass.id, start: 0, length: 4, name: "Bass A" })
    ).clip;
    await call(mcp(), "add_notes", {
      clipId: bassClip.id,
      notes: [
        { pitch: 36, start: 0.03, length: 0.5, velocity: 110 },
        { pitch: 36, start: 0.98, length: 0.5 },
        { pitch: 43, start: 2.04, length: 0.5, velocity: 90 },
        { pitch: 41, start: 3.46, length: 0.5 },
      ],
    });
    await call(mcp(), "quantize_notes", { clipId: bassClip.id, grid: 0.5, strength: 1 });
    await call(mcp(), "duplicate_clip", { clipId: bassClip.id });

    // Keys: two bars of chords.
    const keysClip = (
      await call<{ clip: Clip }>(mcp(), "create_midi_clip", { trackId: keys.id, start: 0, length: 8, name: "Chords" })
    ).clip;
    await call(mcp(), "add_notes", {
      clipId: keysClip.id,
      notes: [60, 64, 67].flatMap((pitch) => [
        { pitch, start: 0, length: 4, velocity: 80 },
        { pitch: pitch + 5, start: 4, length: 4, velocity: 80 },
      ]),
    });

    // An imported audio clip at bar 3 (beats 8..10).
    const wavPath = join(workDir, "sine.wav");
    writeFileSync(wavPath, sineWav(AUDIO_SECONDS, SAMPLE_RATE));
    await call(mcp(), "import_audio_clip", { trackId: drums.id, filePath: wavPath, start: 8 });

    await call(mcp(), "set_loop_transport", { enabled: true, start: 0, length: 8 });
    await call(mcp(), "save_project", { path: join(workDir, "demo.vibe") });

    project = await call<Project>(mcp(), "get_project");
  });

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-036 AC1 the scripted session produces the expected get_project snapshot (normalized fixture)", async () => {
    const notes: Record<string, Note[]> = {};
    for (const track of built().tracks)
      for (const clip of track.clips)
        if (clip.kind === "midi")
          notes[clip.id] = (await call<{ notes: Note[] }>(mcp(), "list_notes", { clipId: clip.id })).notes;
    const actual = normalizeSnapshot({ project: built(), notes }, workDir);

    if (updateFixture) await writeFixture(actual);
    const expected: unknown = JSON.parse(readFileSync(fixturePath, "utf8"));
    expect(actual).toEqual(expected);
  });

  it("T-036 AC2 render_project of the song is not silent and has the expected length (+-1 sample)", async () => {
    // Expected length computed from the project: song = beat 0 to the latest clip end (ADR-035), at the
    // project's constant tempo, rounded to whole samples.
    const songEndBeats = Math.max(...built().tracks.flatMap((track) => track.clips.map((c) => c.start + c.length)));
    const expectedFrames = Math.round(((songEndBeats * 60) / built().tempoBpm) * SAMPLE_RATE);
    expect(songEndBeats).toBe(10); // the scenario's audio clip ends at beat 10
    expect(expectedFrames).toBe(300000); // 10 beats at 96 BPM = 6.25 s

    const path = join(workDir, "song.wav");
    const result = await call<{ path: string; lengthSamples: number; sampleRate: number; peakDb: number }>(
      mcp(),
      "render_project",
      { path, sampleRate: SAMPLE_RATE },
    );
    expect(result.path).toBe(path);
    expect(result.sampleRate).toBe(SAMPLE_RATE);
    expect(Math.abs(result.lengthSamples - expectedFrames)).toBeLessThanOrEqual(1);

    const wav = readWav(path);
    expect(wav.sampleRate).toBe(SAMPLE_RATE);
    expect(wav.channels).toBe(2);
    expect(Math.abs(wav.frames - expectedFrames)).toBeLessThanOrEqual(1);
    const peakDb = 20 * Math.log10(wav.peak);
    expect(peakDb).toBeGreaterThan(-30);
    expect(Math.abs(peakDb - result.peakDb)).toBeLessThan(0.01);

    // Rendering changes nothing in the project.
    expect(await call(mcp(), "get_project")).toEqual(built());
  });
});

describe("T-036 MCP tool list", () => {
  it("T-036 AC3 every schema command with mcp: true is listed with a description >= 20 chars and an input schema", async () => {
    const dir = join(repoRoot, "schema", "commands");
    const commands = readdirSync(dir)
      .filter((file) => file.endsWith(".json"))
      .map((file) => JSON.parse(readFileSync(join(dir, file), "utf8")) as { name: string; mcp: boolean })
      .filter((command) => command.mcp);
    expect(commands.length).toBeGreaterThan(0);

    // Lists tools without an engine: the tool list comes from the schema, not from the engine.
    const port = await closedPort();
    const session = await startMcp({ args: ["--engine-url", `ws://127.0.0.1:${port}`] });
    try {
      const { tools } = await session.client.listTools();
      const byName = new Map(tools.map((tool) => [tool.name, tool]));
      for (const command of commands) {
        const tool = byName.get(toolNameForCommand(command.name));
        expect(tool, `tool for ${command.name}`).toBeDefined();
        expect(tool?.description?.trim().length ?? 0, `description of ${command.name}`).toBeGreaterThanOrEqual(20);
        expect(tool?.inputSchema.type, `inputSchema of ${command.name}`).toBe("object");
        expect(typeof tool?.inputSchema, `inputSchema of ${command.name}`).toBe("object");
      }
    } finally {
      await session.close();
    }
  });
});
