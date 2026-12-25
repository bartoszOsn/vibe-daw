// T-132: what an agent sees of audio warp through the real MCP server: the state of the stretched audio in get_project, and
// a structured error instead of a long wait when it renders too early. T-133: from a recording to a clip in tempo and key.
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import type { Clip, Project } from "@vibe-daw/schema";
import { afterAll, beforeAll, expect, it } from "vitest";
import { startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";
import { pcm16Wav } from "./wav.js";

let engine: RunningEngine | undefined;
let session: McpSession | undefined;
let folder: string;

beforeAll(async () => {
  folder = mkdtempSync(join(tmpdir(), "vibe-t132-"));
  engine = await startEngine();
  session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
});

afterAll(async () => {
  await session?.close();
  await engine?.stop();
  rmSync(folder, { recursive: true, force: true });
});

async function tool(name: string, args: Record<string, unknown>): Promise<CallToolResult> {
  if (!session) throw new Error("MCP session not started");
  return (await session.client.callTool({ name, arguments: args })) as CallToolResult;
}

function json(result: CallToolResult): unknown {
  const [item] = result.content;
  return JSON.parse(item?.type === "text" ? item.text : "null");
}

async function call<T>(name: string, args: Record<string, unknown> = {}): Promise<T> {
  const result = await tool(name, args);
  expect(result.isError ?? false, JSON.stringify(result.content)).toBe(false);
  return json(result) as T;
}

it("T-132 an agent sees the state of warped clips and is told to wait before a render", async () => {
  const wav = join(folder, "loop.wav");
  const saw = (frame: number): number => ((frame % 200) / 200 - 0.5) * 0.5;
  writeFileSync(wav, pcm16Wav(60 * 48000, 48000, [saw, saw]));
  await call("new_project", { tempoBpm: 90 });
  const { track } = await call<{ track: { id: string } }>("create_track", { kind: "audio" });
  // Each source tempo needs a stretched copy of its own: far more than 30 s of work together.
  const ids: string[] = [];
  for (let i = 0; i < 24; ++i) {
    const { clip } = await call<{ clip: Clip }>("import_audio_clip", {
      trackId: track.id,
      filePath: wav,
      start: i * 100,
    });
    await call("resize_clip", { clipId: clip.id, length: 4 });
    const warped = await call<{ clip: Clip }>("set_warp_clip", {
      clipId: clip.id,
      enabled: true,
      sourceBpm: 100 + i,
    });
    expect(warped.clip.warp).toEqual({ sourceBpm: 100 + i, state: "stretching" });
    ids.push(clip.id);
  }

  const started = Date.now();
  const refused = await tool("render_project", { path: join(folder, "mix.wav"), start: 0, end: 8 });
  expect(Date.now() - started).toBeLessThan(5000);
  expect(refused.isError).toBe(true);
  const { error } = json(refused) as {
    error: { code: string; data: { clipIds: string[]; estimatedSeconds: number } };
  };
  expect(error.code).toBe("still_stretching");
  expect(error.data.estimatedSeconds).toBeGreaterThan(30);
  expect(error.data.clipIds).toContain(ids[ids.length - 1]);

  // One clip alone is worth waiting for.
  for (const clipId of ids.slice(1)) await call("delete_clip", { clipId });
  await call("render_project", { path: join(folder, "mix.wav"), start: 0, end: 8 });
  const project = await call<Project>("get_project");
  expect(project.tracks[0]?.clips[0]?.warp).toEqual({ sourceBpm: 100, state: "ready" });
}, 120_000);

it("T-133 an agent detects a tempo, warps with it and changes the pitch", async () => {
  // 8 bars of clicks at 96 BPM, every other one lower.
  const wav = join(folder, "clicks.wav");
  const beat = 30000;
  const click = (frame: number): number => {
    const t = (frame % beat) / 48000;
    const frequency = Math.floor(frame / beat) % 2 === 0 ? 1500 : 500;
    return 0.6 * Math.exp(-60 * t) * Math.sin(2 * Math.PI * frequency * t);
  };
  writeFileSync(wav, pcm16Wav(32 * beat, 48000, [click, click]));

  const found = await call<{
    bpm: number;
    confidence: number;
    alternatives: { bpm: number; confidence: number }[];
    beats: number[];
  }>("detect_tempo", { filePath: wav });
  expect(found.bpm).toBe(96);
  expect(found.confidence).toBeGreaterThanOrEqual(0.5);
  expect(found.alternatives.map((other) => other.bpm)).toContain(192);
  expect(found.beats).toHaveLength(32);
  found.beats.forEach((time, i) => {
    expect(Math.abs(time - i * 0.625)).toBeLessThan(0.02);
  });

  await call("new_project", { tempoBpm: 120 });
  const { track } = await call<{ track: { id: string } }>("create_track", { kind: "audio" });
  const { clip } = await call<{ clip: Clip }>("import_audio_clip", { trackId: track.id, filePath: wav, start: 0 });
  const warped = await call<{ clip: Clip }>("set_warp_clip", { clipId: clip.id, enabled: true });
  expect(warped.clip.warp?.sourceBpm).toBe(96);
  expect(warped.clip.length).toBeCloseTo(32, 6);
  const pitched = await call<{ clip: Clip }>("set_pitch_clip", { clipId: clip.id, semitones: -5 });
  expect(pitched.clip.pitch).toMatchObject({ semitones: -5, cents: 0 });
  expect(pitched.clip.length).toBe(warped.clip.length);
  await call("render_project", { path: join(folder, "pitched.wav"), start: 0, end: 4 });
  expect((await call<Project>("get_project")).tracks[0]?.clips[0]?.pitch?.state).toBe("ready");

  const refused = json(await tool("detect_tempo", {})) as { error: { code: string } };
  expect(refused.error.code).toBe("invalid_params");
}, 60_000);
