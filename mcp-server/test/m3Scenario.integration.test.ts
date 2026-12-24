// T-067: the M3 integration scenario. A scripted MCP client builds a prepared project only through MCP tools (real
// MCP server process dist/main.js -> real headless engine on port 0):
//  - "Bass": a MIDI track with the built-in synth playing low notes (C2, G1, F1) at full velocity, fader +6 dB,
//  - "Hats": an audio track with a generated hi-hat loop (inharmonic partials 4.5-14 kHz) at a low fader level,
//  - the master fader at +6 dB, so the mix clips (the tracks alone peak about 4 dB below full scale).
// It then listens like an agent would: `analyze_audio` on each track alone, on both tracks as a set and on the
// master, and `audition_plugin` on the built-in synth with a parameter preset (the built-in synth has no preset
// files or factory programs, so its "preset" is a parameter set; A-T067). It checks
//  - AC1: the bass track's spectrum has the bass band dominant, the hi-hat track's the presence/air bands,
//  - AC2: the master result reports clipped samples and its description mentions clipping,
//  - AC3: every analysis tool response (analyze_audio and audition_plugin) arrives within 15 s, measured around
//    each MCP call, with the MCP default spectrogram image (1024x512) included.
//
// No fixture: the assertions are properties of the analysis (dominant band, clipping, timing), not stored numbers,
// so the scenario does not need regenerating when the analysis maths changes slightly.
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";
import { pcm16Wav } from "./wav.js";

const TEMPO_BPM = 120;
const SAMPLE_RATE = 48000;
/** Song length: 8 beats at 120 BPM = 4 s. */
const SONG_BEATS = 8;
/** AC3: the longest an analysis tool response may take. */
const MAX_RESPONSE_MS = 15_000;

interface Band {
  name: string;
  lowHz: number;
  highHz: number;
  powerDb: number;
  relativeDb: number;
}
interface Levels {
  integratedLufs: number;
  samplePeakDb: number;
  truePeakDb: number;
  clippedSamples: number;
}
interface Analysis {
  levels: Levels;
  spectrum: { bands: Band[]; centroidHz: number };
  description: string;
  target?: string;
  trackIds?: string[];
  durationSeconds: number;
}
interface Audition extends Analysis {
  pluginId: string;
  category: string;
  presets: unknown[];
  parameters: { id: string; value?: number }[];
}
interface Timed<T> {
  result: T;
  /** Wall time of the MCP tool call in ms (request sent to response received). */
  ms: number;
  images: number;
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

/** Calls an analysis tool (result in structuredContent, ADR-088), measuring the response time. */
async function timedAnalysis<T>(session: McpSession, name: string, args: Record<string, unknown>): Promise<Timed<T>> {
  const begin = performance.now();
  const result = (await session.client.callTool({ name, arguments: args })) as CallToolResult;
  const ms = performance.now() - begin;
  expect(result.isError ?? false, `${name}: ${textOf(result)}`).toBe(false);
  return {
    result: result.structuredContent as T,
    ms,
    images: result.content.filter((item) => item.type === "image").length,
  };
}

/** The band with the highest energy. */
function loudestBand(analysis: Analysis): Band {
  const bands = analysis.spectrum.bands;
  expect(bands.map((band) => band.name)).toEqual(["sub", "bass", "lowMid", "mid", "upperMid", "presence", "air"]);
  return bands.reduce((best, band) => (band.relativeDb > best.relativeDb ? band : best));
}

function band(analysis: Analysis, name: string): Band {
  const found = analysis.spectrum.bands.find((b) => b.name === name);
  if (!found) throw new Error(`no band ${name}`);
  return found;
}

/** Share (0..1) of the 20 Hz-20 kHz energy in the given bands (relativeDb is relative to that energy, ADR-076). */
function share(analysis: Analysis, names: string[]): number {
  return names.reduce((sum, name) => sum + 10 ** (band(analysis, name).relativeDb / 10), 0);
}

/**
 * A quiet hi-hat loop: 8th notes over the whole song, each hit a sum of inharmonic partials between 4.5 and
 * 14 kHz with a fast decay (deterministic, no noise), every second hit softer. 48 kHz mono 16-bit.
 */
function hatLoopWav(): Buffer {
  const frames = Math.round(((SONG_BEATS * 60) / TEMPO_BPM) * SAMPLE_RATE);
  const hitFrames = (0.5 * 60 * SAMPLE_RATE) / TEMPO_BPM; // an 8th note
  const partials = [4520, 5370, 6330, 7410, 8170, 9920, 11230, 13870];
  return pcm16Wav(frames, SAMPLE_RATE, [
    (i) => {
      const hit = Math.floor(i / hitFrames);
      const t = (i - hit * hitFrames) / SAMPLE_RATE;
      const gain = hit % 2 === 0 ? 0.5 : 0.3;
      const sum = partials.reduce((acc, f) => acc + Math.sin(2 * Math.PI * f * t), 0);
      return (gain * Math.exp(-t * 45) * sum) / partials.length;
    },
  ]);
}

describe("T-067 M3 scenario: an agent listens to a prepared project through the MCP analysis tools", () => {
  let engine: RunningEngine | undefined;
  let session: McpSession | undefined;
  let workDir = "";
  let bassId = "";
  let hatsId = "";
  const analyses = new Map<string, Timed<Analysis>>();
  const auditions = new Map<string, Timed<Audition>>();

  const mcp = (): McpSession => {
    if (!session) throw new Error("MCP session not started");
    return session;
  };
  const analysis = (key: string): Analysis => {
    const found = analyses.get(key);
    if (!found) throw new Error(`the scenario did not analyse ${key}`);
    return found.result;
  };
  const audition = (key: string): Audition => {
    const found = auditions.get(key);
    if (!found) throw new Error(`the scenario did not audition ${key}`);
    return found.result;
  };

  beforeAll(async () => {
    workDir = mkdtempSync(join(tmpdir(), "vibe-t067-"));
    engine = await startEngine(); // --headless --port 0, isolated HOME
    session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });

    // Build the project. Every step is an MCP tool call; nothing talks to the engine directly.
    await call(mcp(), "new_project", { tempoBpm: TEMPO_BPM });

    // Bass: built-in synth (saw + sine through a 3 kHz low-pass), low notes at full velocity, fader +6 dB.
    bassId = (await call<{ track: { id: string } }>(mcp(), "create_track", { kind: "midi", name: "Bass" })).track.id;
    await call(mcp(), "add_instrument_device", { trackId: bassId, pluginId: "synth" });
    const bassClip = (
      await call<{ clip: { id: string } }>(mcp(), "create_midi_clip", {
        trackId: bassId,
        start: 0,
        length: SONG_BEATS,
        name: "Bassline",
      })
    ).clip;
    await call(mcp(), "add_notes", {
      clipId: bassClip.id,
      notes: [36, 36, 31, 29].map((pitch, i) => ({ pitch, start: i * 2, length: 1.75, velocity: 127 })),
    });

    await call(mcp(), "set_volume_mixer", { trackId: bassId, volumeDb: 6 });

    // Hats: the generated loop as an audio clip, fader -12 dB (quiet).
    hatsId = (await call<{ track: { id: string } }>(mcp(), "create_track", { kind: "audio", name: "Hats" })).track.id;
    const hatPath = join(workDir, "hats.wav");
    writeFileSync(hatPath, hatLoopWav());
    await call(mcp(), "import_audio_clip", { trackId: hatsId, filePath: hatPath, start: 0 });
    await call(mcp(), "set_volume_mixer", { trackId: hatsId, volumeDb: -12 });

    // Master fader +6 dB: the full-velocity bass now goes over full scale.
    await call(mcp(), "set_volume_mixer", { trackId: "master", volumeDb: 6 });

    // Listen. Each analysis tool call is timed (AC3); the MCP default includes the spectrogram image.
    analyses.set("bass", await timedAnalysis(mcp(), "analyze_audio", { target: "tracks", trackIds: [bassId] }));
    analyses.set("hats", await timedAnalysis(mcp(), "analyze_audio", { target: "tracks", trackIds: [hatsId] }));
    analyses.set(
      "bass+hats",
      await timedAnalysis(mcp(), "analyze_audio", { target: "tracks", trackIds: [bassId, hatsId] }),
    );
    analyses.set("master", await timedAnalysis(mcp(), "analyze_audio", { target: "master" }));

    // Audition the built-in synth: its initial state, then a "preset" (parameter set) with the level at -12 dB.
    auditions.set("synth", await timedAnalysis(mcp(), "audition_plugin", { pluginId: "synth" }));
    auditions.set(
      "synth level -12",
      await timedAnalysis(mcp(), "audition_plugin", {
        pluginId: "synth",
        parameters: [{ parameterId: "level", value: -12 }],
      }),
    );
  }, 300_000);

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-067 AC1 the bass track's result has the bass band dominant, the hi-hat track's the presence/air bands", () => {
    const bass = analysis("bass");
    expect(bass).toMatchObject({ target: "tracks", trackIds: [bassId] });
    expect(bass.durationSeconds).toBeCloseTo((SONG_BEATS * 60) / TEMPO_BPM, 6);
    expect(loudestBand(bass).name).toBe("bass");
    // Clearly dominant: more than half of the energy, and the description names it.
    expect(share(bass, ["bass"])).toBeGreaterThan(0.5);
    expect(bass.description).toContain("most energy in bass");

    const hats = analysis("hats");
    expect(hats).toMatchObject({ target: "tracks", trackIds: [hatsId] });
    expect(["presence", "air"]).toContain(loudestBand(hats).name);
    // Presence + air hold most of the energy; nothing worth mentioning below 2 kHz.
    expect(share(hats, ["presence", "air"])).toBeGreaterThan(0.8);
    expect(share(hats, ["sub", "bass", "lowMid", "mid"])).toBeLessThan(0.01);
    // The hi-hat track is the quiet one.
    expect(hats.levels.integratedLufs).toBeLessThan(bass.levels.integratedLufs - 10);

    // The set of both tracks: still bass-dominated (the quiet hats add only a little energy up high).
    const both = analysis("bass+hats");
    expect(both).toMatchObject({ target: "tracks", trackIds: [bassId, hatsId] });
    expect(loudestBand(both).name).toBe("bass");
    expect(band(both, "air").powerDb).toBeGreaterThan(band(bass, "air").powerDb + 6);
    expect(both.spectrum.centroidHz).toBeGreaterThan(bass.spectrum.centroidHz);

    // The master is the same mix 6 dB louder.
    expect(loudestBand(analysis("master")).name).toBe("bass");

    // The built-in synth audition: an instrument with factory presets (T-128), playing the reference phrase.
    const synth = audition("synth");
    expect(synth).toMatchObject({ pluginId: "synth", category: "instrument" });
    expect(synth.presets).toContainEqual({ id: "program:0", kind: "program", name: "Init" });
    expect(synth.levels.integratedLufs).toBeGreaterThan(-40);
    const quieter = audition("synth level -12");
    expect(quieter.parameters.find((p) => p.id === "level")?.value).toBeCloseTo(-12, 3);
    // The level parameter is linear in dB, so the parameter set is heard as 12 LU quieter.
    expect(quieter.levels.integratedLufs - synth.levels.integratedLufs).toBeCloseTo(-12, 0);
    expect(quieter.description).not.toBe(synth.description);
  });

  it("T-067 AC2 the master result reports clipping and the description mentions it", () => {
    const master = analysis("master");
    expect(master.target).toBe("master");
    expect(master.levels.clippedSamples).toBeGreaterThan(0);
    expect(master.levels.samplePeakDb).toBeGreaterThan(0);
    expect(master.description).toMatch(/\bclipping\b/i);
    expect(master.description).toContain(`Clipping: ${master.levels.clippedSamples} samples at or above 0 dBFS`);
    expect(master.description).not.toMatch(/no clipped samples/i);
    // Clipping comes from the +6 dB master fader: the same tracks without the master (target "tracks") peak 6 dB
    // lower, below full scale.
    expect(master.levels.samplePeakDb - analysis("bass+hats").levels.samplePeakDb).toBeCloseTo(6, 0);
    expect(analysis("bass+hats").levels.clippedSamples).toBe(0);
    // The quiet hats alone do not clip.
    expect(analysis("hats").levels.clippedSamples).toBe(0);
    expect(analysis("hats").description).toMatch(/no clipped samples/i);
  });

  it("T-067 AC3 every analysis tool response arrives within 15 s", () => {
    const timings = [
      ...[...analyses].map(([key, timed]) => [`analyze_audio ${key}`, timed] as const),
      ...[...auditions].map(([key, timed]) => [`audition_plugin ${key}`, timed] as const),
    ];
    expect(timings).toHaveLength(6);
    for (const [label, timed] of timings) {
      console.log(`T-067 AC3 ${label}: ${Math.round(timed.ms)} ms`);
      // Measured with the default spectrogram image in the response (the MCP default).
      expect(timed.images, label).toBe(1);
      expect(timed.ms, label).toBeLessThanOrEqual(MAX_RESPONSE_MS);
    }
  });
});
