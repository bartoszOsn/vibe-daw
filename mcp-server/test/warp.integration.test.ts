// T-132: what an agent sees of audio warp through the real MCP server: the state of the stretched audio in get_project, and
// a structured error instead of a long wait when it renders too early.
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
