// T-087: the M4 integration scenario. A scripted MCP client works on a project only through MCP tools (real MCP
// server process dist/main.js -> real headless engine started with --test-devices on port 0):
//  - selects the "Vibe Test" audio device, whose input "Test In 1" plays a generated 440 Hz sine (ADR-097),
//  - records one take on two armed tracks at once (ADR-105/107): "Keys" (built-in synth, MIDI input "Vibe Test MIDI
//    In", three notes played into it with test.injectMidi) and "Mic" (audio, input "Test In 1"), then trims both
//    takes to 4 beats and disarms the tracks,
//  - saves versions: "setup" (tracks only), "takes" (the recorded clips), "automated" (after adding a volume rise on
//    Mic and an automation of the synth's level parameter on Keys),
//  - compares "takes" and "automated" with A/B (toggles to A and back to B) and diffs the versions,
//  - exports the song (beats 0-4) as a 24-bit WAV and a 320 kbps MP3.
// It checks
//  - AC1: the final get_project (plus the recorded notes), list_versions and diff_versions against a stored fixture,
//  - AC2: both exported files exist, decode (WAV reader / mpg123) and have the expected duration ±1 frame.
//
// What varies between runs and how the fixture handles it (everything else is compared exactly):
//  - ids (tracks, clips, devices) become "<kind:n>" in order of first appearance, also inside automation targets
//    ("device:<id>:level") and in the diff's changes;
//  - version timestamps become "<timestamp>" (checked to be ISO 8601 and in save order first);
//  - the recorded audio file's content hash becomes "audio/<sha256:n>.wav": where in the input loop the take starts
//    depends on timing. The recorded file itself is checked instead: 32-bit float at 48 kHz, at least the 4 beats
//    the clip uses, and the sine's level (peak 0.5, RMS 0.354) - silence or a wrong input would fail;
//  - the MIDI take's notesHash becomes "<notesHash:n>" and the notes are stored relative to the first note's start
//    (the take starts on the engine's next message-loop turn, so when the first note lands varies). The first
//    note's start is checked to lie inside the take; the notes' distances and lengths are exact (the three notes
//    are injected in one batch with sample timestamps) and compared to 1/1000 beat.
// The take lengths depend on when stop_transport arrives, so the scenario trims both takes to 4 beats with
// resize_clip (as an agent would) after checking they are at least that long.
//
// Fixture: test/fixtures/m4-scenario.json. To update it after an intended change of the engine or the scenario, run
// from the repo root:
//
//   VIBE_UPDATE_GOLDENS=1 pnpm --filter @vibe-daw/mcp-server exec vitest run test/m4Scenario.integration.test.ts
//
// then review `git diff mcp-server/test/fixtures/m4-scenario.json` and explain the change in the task report (same
// rule as the golden renders). Without the variable the test only compares and never writes.
import { mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { MPEGDecoder } from "mpg123-decoder";
import { format, resolveConfig } from "prettier";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { EngineClient } from "../src/engineClient.js";
import { mcpServerDir, startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";
import { pcm16Wav, readWav, toDb } from "./wav.js";

const fixturePath = join(mcpServerDir, "test", "fixtures", "m4-scenario.json");
const updateFixture = process.env["VIBE_UPDATE_GOLDENS"] === "1";

const TEMPO_BPM = 120;
const SAMPLE_RATE = 48000;
/** Both takes are trimmed to this length; the exports cover beats 0 to SONG_BEATS (2 s at 120 BPM). */
const SONG_BEATS = 4;
const SAMPLES_PER_BEAT = (SAMPLE_RATE * 60) / TEMPO_BPM;
/** The test audio input: a 440 Hz sine at this amplitude (1 s loop = 440 whole periods, seamless). */
const INPUT_AMPLITUDE = 0.5;
/** Notes played into the test MIDI input: [pitch, velocity, start in samples from the first note]. */
const PLAYED_NOTES = [
  [60, 90, 0],
  [64, 100, SAMPLES_PER_BEAT / 2],
  [67, 110, SAMPLES_PER_BEAT],
] as const;
/** Every played note lasts 0.2 beats. */
const NOTE_SAMPLES = SAMPLES_PER_BEAT / 5;
const MP3_SAMPLE_RATE = 44100;

interface Clip {
  id: string;
  trackId: string;
  kind: "midi" | "audio";
  name: string;
  start: number;
  length: number;
  audioFile?: string;
  notesHash?: string;
}
interface Device {
  id: string;
  pluginId: string;
}
interface AutomationLane {
  target: string;
}
interface Track {
  id: string;
  name: string;
  kind: string;
  clips: Clip[];
  devices: Device[];
  automation?: AutomationLane[];
}
interface Project {
  tracks: Track[];
  master: { id: string; devices: Device[]; automation?: AutomationLane[] };
  path?: string;
  audioFolder?: string;
}
interface Note {
  id: string;
  pitch: number;
  start: number;
  length: number;
  velocity: number;
}
interface ProjectVersion {
  id: string;
  name: string;
  timestamp: string;
  parent?: string;
  auto: boolean;
}
interface VersionList {
  versions: ProjectVersion[];
  current?: string;
}
interface VersionChange {
  kind: string;
  description: string;
  trackId?: string;
  clipId?: string;
  deviceId?: string;
  returnTrackId?: string;
  target?: string;
  fromText?: string;
  toText?: string;
}
interface VersionDiff {
  from: string;
  to: string;
  summary: string;
  changeCount: number;
  changes: VersionChange[];
  truncated: boolean;
}
interface Recording {
  active: boolean;
  currentBeat?: number;
  trackIds: string[];
}
interface AbResult {
  project: Project;
  ab: { a: string; b: string; active: string };
  autoVersion?: ProjectVersion;
}
interface ExportResult {
  path: string;
  format: string;
  sampleRate: number;
  channels: number;
  lengthSamples: number;
  peakDb: number;
}

/** Everything the fixture of AC1 compares. */
interface Snapshot {
  project: Project;
  notes: Record<string, Note[]>;
  versions: VersionList;
  diffs: VersionDiff[];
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

const sleep = (ms: number): Promise<void> => new Promise((resolve) => setTimeout(resolve, ms));

/** Polls get_transport until the recording has reached `beat` (or throws after 15 s). */
async function waitForRecordedBeat(session: McpSession, beat: number): Promise<void> {
  const deadline = Date.now() + 15_000;
  for (;;) {
    const { recording } = await call<{ recording: Recording }>(session, "get_transport");
    if (!recording.active) throw new Error(`the recording ended before beat ${beat}: ${JSON.stringify(recording)}`);
    if ((recording.currentBeat ?? 0) >= beat) return;
    if (Date.now() > deadline)
      throw new Error(`the recording did not reach beat ${beat}: ${JSON.stringify(recording)}`);
    await sleep(50);
  }
}

type TestMidiInput = { id: string; name: string; enabled: boolean };

/**
 * Waits until Tracktion's asynchronous device-list rebuilds have settled and returns the test MIDI input (as in
 * mcp.integration.test.ts, T-073/T-074): a rebuild ends a recording in progress, so the take starts only once the
 * test MIDI input is listed and the MIDI input and audio device lists read the same three times in a row.
 */
async function settledTestMidiInput(session: McpSession): Promise<TestMidiInput> {
  const deadline = Date.now() + 10_000;
  let previous = "";
  let sameReads = 0;
  for (;;) {
    const { inputs } = await call<{ inputs: TestMidiInput[] }>(session, "list_midi_inputs");
    const snapshot = JSON.stringify([inputs, await call(session, "get_audio_devices")]);
    const input = inputs.find((i) => i.name === "Vibe Test MIDI In");
    sameReads = input && snapshot === previous ? sameReads + 1 : 0;
    previous = snapshot;
    if (input && sameReads >= 2) return input;
    if (Date.now() > deadline) throw new Error(`the device lists did not settle: ${snapshot}`);
    await sleep(100);
  }
}

/** The test audio input's file: 1 s of a 440 Hz sine, 48 kHz mono 16-bit. */
function sineWav(): Buffer {
  return pcm16Wav(SAMPLE_RATE, SAMPLE_RATE, [(i) => INPUT_AMPLITUDE * Math.sin((2 * Math.PI * 440 * i) / SAMPLE_RATE)]);
}

// ---------------------------------------------------------------------------------------------------------
// Normalizer

const ISO_TIMESTAMP = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(\.\d+)?(Z|[+-]\d{2}:\d{2})$/;
const round3 = (value: number): number => Math.round(value * 1000) / 1000;

/** See the file comment for the rules. */
function normalizeSnapshot(snapshot: Snapshot, workDir: string): unknown {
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
  const targetOf = (target: string): string => {
    const device = /^device:([^:]+):(.+)$/.exec(target);
    if (device?.[1] && device[2]) return `device:${idOf(device[1])}:${device[2]}`;
    const send = /^send:(.+)$/.exec(target);
    if (send?.[1]) return `send:${idOf(send[1])}`;
    return target;
  };
  const audioFileOf = (audioFile: string): string => {
    const match = /^audio\/([0-9a-f]{64})\.(wav|aiff|flac)$/.exec(audioFile);
    if (!match?.[1]) throw new Error(`unexpected audioFile ${audioFile}`);
    return `audio/${placeholder("sha256", match[1], audioHashes)}.${match[2]}`;
  };
  const textOrAudio = (text: string): string =>
    /^audio\/[0-9a-f]{64}\./.test(text) ? audioFileOf(text) : (ids.get(text) ?? text);

  const project = structuredClone(snapshot.project);
  if (project.path !== undefined) {
    if (!project.path.startsWith(workDir)) throw new Error(`project path ${project.path} not in ${workDir}`);
    expect(project.audioFolder).toBe(join(project.path, "audio")); // T-210
    project.path = `<workDir>${project.path.slice(workDir.length).replaceAll("\\", "/")}`;
  }
  delete project.audioFolder; // the folder in `path` (checked above) or a temporary one
  const normalizeLanes = (lanes: AutomationLane[] | undefined): void => {
    for (const lane of lanes ?? []) lane.target = targetOf(lane.target);
  };
  for (const device of project.master.devices) device.id = idOf(device.id);
  normalizeLanes(project.master.automation);
  for (const track of project.tracks) {
    track.id = idOf(track.id);
    for (const device of track.devices) device.id = idOf(device.id);
    for (const clip of track.clips) {
      clip.id = idOf(clip.id);
      clip.trackId = idOf(clip.trackId);
      if (clip.notesHash !== undefined) clip.notesHash = placeholder("notesHash", clip.notesHash, hashes);
      if (clip.audioFile !== undefined) clip.audioFile = audioFileOf(clip.audioFile);
    }
    normalizeLanes(track.automation);
  }

  // Recorded notes: relative to the first note's start (by start, then pitch), ids dropped, beats to 1/1000.
  const notes = Object.fromEntries(
    Object.entries(snapshot.notes)
      .map(([clipId, clipNotes]) => {
        const sorted = [...clipNotes].sort((a, b) => a.start - b.start || a.pitch - b.pitch);
        const first = sorted[0]?.start ?? 0;
        return [
          idOf(clipId),
          sorted.map((note) => {
            const rest: Partial<Note> = { ...note };
            delete rest.id;
            delete rest.start;
            return { ...rest, startFromFirstNote: round3(note.start - first), length: round3(note.length) };
          }),
        ] as const;
      })
      .sort(([a], [b]) => a.localeCompare(b, "en", { numeric: true })),
  );

  const versions = {
    ...snapshot.versions,
    versions: snapshot.versions.versions.map((version) => {
      if (!ISO_TIMESTAMP.test(version.timestamp)) throw new Error(`timestamp ${version.timestamp} is not ISO 8601`);
      return { ...version, timestamp: "<timestamp>" };
    }),
  };

  const diffs = snapshot.diffs.map((diff) => ({
    ...diff,
    changes: diff.changes.map((change) => {
      const normalized: VersionChange = { ...change };
      for (const key of ["trackId", "clipId", "deviceId", "returnTrackId"] as const) {
        const value = change[key];
        if (value !== undefined) normalized[key] = idOf(value);
      }
      if (change.target !== undefined) normalized.target = targetOf(change.target);
      if (change.fromText !== undefined) normalized.fromText = textOrAudio(change.fromText);
      if (change.toText !== undefined) normalized.toText = textOrAudio(change.toText);
      return normalized;
    }),
  }));

  return { project, notes, versions, diffs };
}

async function writeFixture(path: string, value: unknown): Promise<void> {
  const options = (await resolveConfig(path)) ?? {};
  writeFileSync(path, await format(JSON.stringify(value), { ...options, parser: "json" }));
}

// ---------------------------------------------------------------------------------------------------------

describe("T-087 M4 scenario: record, automate, version, compare and export only through MCP tools", () => {
  let engine: RunningEngine | undefined;
  let session: McpSession | undefined;
  let workDir = "";
  let projectPath = "";
  let keysId = "";
  let micId = "";
  /** The notes as recordingProgress reported them at stop (beats relative to the take start). */
  let recordedTake: { pitch: number; start: number; length: number; velocity: number; held: boolean }[] = [];
  /** The takes as get_project reported them right after stop_transport, before trimming. */
  let rawTakes: Clip[] = [];
  let takesProject: Project | undefined;
  let abToA: AbResult | undefined;
  let abToB: AbResult | undefined;
  let finalProject: Project | undefined;
  let wavExport: ExportResult | undefined;
  let mp3Export: ExportResult | undefined;
  const wavPath = (): string => join(workDir, "song.wav");
  const mp3Path = (): string => join(workDir, "song.mp3");

  const mcp = (): McpSession => {
    if (!session) throw new Error("MCP session not started");
    return session;
  };
  const required = <T>(value: T | undefined, what: string): T => {
    if (value === undefined) throw new Error(`the scenario did not produce ${what}`);
    return value;
  };

  beforeAll(async () => {
    workDir = mkdtempSync(join(tmpdir(), "vibe-t087-"));
    const inputPath = join(workDir, "input.wav");
    writeFileSync(inputPath, sineWav());
    engine = await startEngine(["--test-devices", "--test-audio-input", inputPath]);
    session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });

    // The script. Every project step is an MCP tool call; only the MIDI "playing" uses the engine's test RPC
    // (test.injectMidi is not an MCP tool, ADR-097).
    await call(mcp(), "new_project", { tempoBpm: TEMPO_BPM });
    await call(mcp(), "set_audio_device", { type: "Vibe Test", sampleRate: SAMPLE_RATE });
    projectPath = join(workDir, "song.vibe"); // the project folder (ADR on project.save)
    await call(mcp(), "save_project", { path: projectPath });

    keysId = (await call<{ track: Track }>(mcp(), "create_track", { kind: "midi", name: "Keys" })).track.id;
    const synthId = (
      await call<{ device: Device }>(mcp(), "add_instrument_device", { trackId: keysId, pluginId: "synth" })
    ).device.id;
    micId = (await call<{ track: Track }>(mcp(), "create_track", { kind: "audio", name: "Mic" })).track.id;
    await call(mcp(), "set_volume_mixer", { trackId: micId, volumeDb: -6 });
    await call(mcp(), "save_version", { name: "setup", note: "Keys (synth) and Mic, nothing recorded" });

    // Record both tracks in one take.
    const midiInput = await settledTestMidiInput(mcp()); // device-list rebuilds would end the take (T-073)
    await call(mcp(), "set_input_track", { trackId: keysId, midiInput: midiInput.id });
    await call(mcp(), "set_input_track", { trackId: micId, audioChannels: ["Test In 1"] });
    await call(mcp(), "set_armed_track", { trackId: keysId, armed: true });
    await call(mcp(), "set_armed_track", { trackId: micId, armed: true });

    const engineClient = new EngineClient({ url: engine.url });
    try {
      engineClient.onNotification((method, params) => {
        if (method !== "transport.recordingProgress") return;
        const take = (params as { takes: { trackId: string; notes?: typeof recordedTake }[] }).takes.find(
          (t) => t.trackId === keysId,
        );
        if (take?.notes) recordedTake = take.notes;
      });
      await engineClient.call("project.get", {}); // connected and registered for notifications

      const started = await call<{ recording: Recording }>(mcp(), "record_transport");
      expect([...started.recording.trackIds].sort()).toEqual([keysId, micId].sort());
      // Play only once the take runs (Tracktion starts recording on the engine's next message-loop turn).
      await waitForRecordedBeat(mcp(), 0.5);
      await engineClient.request("test.injectMidi", {
        events: PLAYED_NOTES.flatMap(([pitch, velocity, at]) => [
          { sampleTime: at, bytes: [0x90, pitch, velocity] },
          { sampleTime: at + NOTE_SAMPLES, bytes: [0x80, pitch, 0] },
        ]),
        relative: true,
      });
      const deadline = Date.now() + 10_000;
      while (!(recordedTake.length === 3 && recordedTake.every((n) => !n.held)) && Date.now() < deadline)
        await sleep(50);
      // Keep recording until both takes cover the song length.
      await waitForRecordedBeat(mcp(), SONG_BEATS + 0.25);
    } finally {
      engineClient.close();
    }
    const stopped = await call<{ recording: Recording }>(mcp(), "stop_transport");
    expect(stopped.recording).toEqual({ active: false, trackIds: [] });

    const afterTake = await call<Project>(mcp(), "get_project");
    rawTakes = afterTake.tracks.flatMap((track) => track.clips);
    // Trim both takes to the song length (an agent would tidy up the same way), disarm, keep as a version.
    for (const clip of rawTakes) await call(mcp(), "resize_clip", { clipId: clip.id, length: SONG_BEATS });
    await call(mcp(), "set_armed_track", { trackId: keysId, armed: false });
    await call(mcp(), "set_armed_track", { trackId: micId, armed: false });
    await call(mcp(), "save_version", { name: "takes" });
    takesProject = await call<Project>(mcp(), "get_project");

    // Automation: a volume rise on Mic over the song, and the synth's level dipping in the middle.
    await call(mcp(), "set_points_automation", {
      trackId: micId,
      target: "volume",
      points: [
        { beat: 0, value: -24 },
        { beat: SONG_BEATS, value: 0 },
      ],
    });
    const { targets } = await call<{ targets: { target: string; kind: string }[] }>(mcp(), "list_targets_automation", {
      trackId: keysId,
    });
    const levelTarget = `device:${synthId}:level`;
    expect(targets.map((t) => t.target)).toContain(levelTarget);
    await call(mcp(), "set_points_automation", {
      trackId: keysId,
      target: levelTarget,
      points: [
        { beat: 0, value: 0.8 },
        { beat: 2, value: 0.4 },
        { beat: SONG_BEATS, value: 0.8 },
      ],
    });
    await call(mcp(), "save_version", { name: "automated", note: "Mic rises, synth level dips" });

    // A/B: "takes" against "automated" (active B = automated, the current state), to A and back to B.
    const set = await call<AbResult>(mcp(), "set_ab_version", { a: "v2", b: "v3" });
    expect(set.ab).toEqual({ a: "v2", b: "v3", active: "b" });
    abToA = await call<AbResult>(mcp(), "toggle_ab_version");
    abToB = await call<AbResult>(mcp(), "toggle_ab_version");

    // Export the song (beats 0-4) as WAV and MP3.
    wavExport = await call<ExportResult>(mcp(), "export_audio", {
      path: wavPath(),
      format: "wav",
      bitDepth: "24",
      start: 0,
      end: SONG_BEATS,
    });
    mp3Export = await call<ExportResult>(mcp(), "export_audio", {
      path: mp3Path(),
      format: "mp3",
      bitrate: 320,
      sampleRate: MP3_SAMPLE_RATE,
      title: "M4 scenario",
      start: 0,
      end: SONG_BEATS,
    });
    finalProject = await call<Project>(mcp(), "get_project");
  }, 300_000);

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-087 AC1 the recorded takes hold the played notes and the test input's sine", () => {
    // Raw takes, before trimming: one MIDI and one audio clip from beat 0, at least the song length long.
    expect(rawTakes.map((clip) => [clip.trackId, clip.kind, clip.start]).sort()).toEqual(
      [
        [keysId, "midi", 0],
        [micId, "audio", 0],
      ].sort(),
    );
    for (const clip of rawTakes) expect(clip.length, clip.name).toBeGreaterThanOrEqual(SONG_BEATS);

    // The notes arrived while recording (live progress) with the played distances and lengths.
    expect(recordedTake.map(({ pitch, velocity, held }) => ({ pitch, velocity, held }))).toEqual(
      PLAYED_NOTES.map(([pitch, velocity]) => ({ pitch, velocity, held: false })),
    );
    const firstStart = recordedTake[0]?.start ?? -1;
    expect(firstStart).toBeGreaterThanOrEqual(0.25); // injected once the take had passed beat 0.5
    expect(firstStart + 1 + 0.2).toBeLessThanOrEqual(SONG_BEATS); // every note inside the trimmed clip
    recordedTake.forEach((note, i) => {
      expect(note.start - firstStart).toBeCloseTo((PLAYED_NOTES[i]?.[2] ?? NaN) / SAMPLES_PER_BEAT, 3);
      expect(note.length).toBeCloseTo(NOTE_SAMPLES / SAMPLES_PER_BEAT, 3);
    });

    // The audio take: a 32-bit float file at the device rate holding the test input (440 Hz sine, peak 0.5).
    const audio = required(
      required(takesProject, "the takes").tracks.find((track) => track.id === micId)?.clips[0]?.audioFile,
      "an audio take",
    );
    const take = readWav(join(projectPath, audio));
    expect(take).toMatchObject({ formatTag: 3, bitsPerSample: 32, sampleRate: SAMPLE_RATE });
    expect(take.frames).toBeGreaterThanOrEqual(SONG_BEATS * SAMPLES_PER_BEAT);
    for (const channel of take.levels) {
      expect(channel.peak).toBeCloseTo(INPUT_AMPLITUDE, 2);
      expect(channel.rms).toBeCloseTo(INPUT_AMPLITUDE / Math.SQRT2, 2);
    }
  });

  it("T-087 AC1 A/B toggles between the takes and the automated version", () => {
    const toA = required(abToA, "the toggle to A");
    expect(toA.ab).toEqual({ a: "v2", b: "v3", active: "a" });
    expect(toA.autoVersion).toBeUndefined(); // nothing unsaved to keep
    const withoutAb = (project: Project): Project => {
      const copy = structuredClone(project) as Project & { ab?: unknown; dirty?: unknown };
      delete copy.ab;
      delete copy.dirty;
      return copy;
    };
    expect(withoutAb(toA.project)).toEqual(withoutAb(required(takesProject, "the takes")));
    const toB = required(abToB, "the toggle back to B");
    expect(toB.ab).toEqual({ a: "v2", b: "v3", active: "b" });
    expect(toB.autoVersion).toBeUndefined();
    expect(withoutAb(toB.project)).toEqual(withoutAb(required(finalProject, "the final project")));
  });

  it("T-087 AC1 the final get_project, list_versions and diff_versions match the stored fixture (ids and timestamps normalized)", async () => {
    const project = required(finalProject, "the final project");
    const notes: Record<string, Note[]> = {};
    for (const track of project.tracks)
      for (const clip of track.clips)
        if (clip.kind === "midi")
          notes[clip.id] = (await call<{ notes: Note[] }>(mcp(), "list_notes", { clipId: clip.id })).notes;
    const versions = await call<VersionList>(mcp(), "list_versions");
    const stamps = versions.versions.map((version) => Date.parse(version.timestamp));
    expect(stamps.every((stamp, i) => i === 0 || stamp >= (stamps[i - 1] ?? Infinity))).toBe(true);
    const diffs: VersionDiff[] = [];
    for (const [from, to] of [
      ["v1", "v2"],
      ["v2", "v3"],
      ["v3", "current"],
    ] as const)
      diffs.push(await call<VersionDiff>(mcp(), "diff_versions", { from, to }));

    // The recorded notes in the project (after trimming): the first one inside the take, as reported live.
    const keysClip = project.tracks.find((track) => track.id === keysId)?.clips[0];
    const keysNotes = notes[keysClip?.id ?? ""] ?? [];
    expect(keysNotes[0]?.start).toBeCloseTo(recordedTake[0]?.start ?? NaN, 3);

    const actual = normalizeSnapshot({ project, notes, versions, diffs }, workDir);
    if (updateFixture) await writeFixture(fixturePath, actual);
    const expected: unknown = JSON.parse(readFileSync(fixturePath, "utf8"));
    expect(actual).toEqual(expected);
  });

  it("T-087 AC2 the exported WAV exists, decodes and lasts the song length ±1 frame", () => {
    const expectedFrames = SONG_BEATS * SAMPLES_PER_BEAT; // 2 s at 48 kHz
    const result = required(wavExport, "the WAV export");
    expect(result).toMatchObject({ path: wavPath(), format: "wav", sampleRate: SAMPLE_RATE, channels: 2 });
    expect(result.lengthSamples).toBe(expectedFrames);
    expect(statSync(wavPath()).isFile()).toBe(true);
    const wav = readWav(wavPath());
    expect(wav).toMatchObject({ formatTag: 1, bitsPerSample: 24, sampleRate: SAMPLE_RATE, channels: 2 });
    expect(Math.abs(wav.frames - expectedFrames)).toBeLessThanOrEqual(1);
    // The mix is audible (synth + recorded sine) and its peak is what the export reported.
    expect(toDb(wav.peak)).toBeGreaterThan(-30);
    expect(Math.abs(toDb(wav.peak) - result.peakDb)).toBeLessThan(0.01);
  });

  it("T-087 AC2 the exported MP3 exists, decodes and lasts the song length ±1 frame", async () => {
    const expectedFrames = (SONG_BEATS * 60 * MP3_SAMPLE_RATE) / TEMPO_BPM; // 2 s at 44.1 kHz
    const result = required(mp3Export, "the MP3 export");
    expect(result).toMatchObject({ path: mp3Path(), format: "mp3", sampleRate: MP3_SAMPLE_RATE, channels: 2 });
    expect(result.lengthSamples).toBe(expectedFrames); // the gapless length (ADR-095/103)
    expect(statSync(mp3Path()).isFile()).toBe(true);

    // Decoded with mpg123, gapless (the LAME tag's encoder delay and padding removed, ADR-095).
    const decoder = new MPEGDecoder({ enableGapless: true });
    await decoder.ready;
    try {
      const decoded = decoder.decode(new Uint8Array(readFileSync(mp3Path())));
      expect(decoded.errors).toEqual([]);
      expect(decoded.sampleRate).toBe(MP3_SAMPLE_RATE);
      expect(decoded.channelData).toHaveLength(2);
      expect(Math.abs(decoded.samplesDecoded - expectedFrames)).toBeLessThanOrEqual(1);
      // The same mix as the WAV: its level within 1 dB of the WAV's (a lossy codec moves the peak a little).
      const peak = Math.max(
        ...decoded.channelData.map((channel) => channel.reduce((m, v) => Math.max(m, Math.abs(v)), 0)),
      );
      expect(Math.abs(toDb(peak) - required(wavExport, "the WAV export").peakDb)).toBeLessThan(1);
    } finally {
      decoder.free();
    }
  });
});
