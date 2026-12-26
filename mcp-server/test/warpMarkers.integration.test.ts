// T-134 AC4: what an agent does with a recording that drifts, through the real MCP server and engine: one query for the
// hits, one call that sets all warp markers, one undo step. The render is read back to check where the hits are.
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import type { Clip, Project } from "@vibe-daw/schema";
import { afterAll, beforeAll, expect, it } from "vitest";
import { startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";
import { pcm16Wav } from "./wav.js";

const RATE = 48000;

let engine: RunningEngine | undefined;
let session: McpSession | undefined;
let folder: string;

beforeAll(async () => {
  folder = mkdtempSync(join(tmpdir(), "vibe-t134-"));
  engine = await startEngine();
  session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
});

afterAll(async () => {
  await session?.close();
  await engine?.stop();
  rmSync(folder, { recursive: true, force: true });
});

async function call<T>(name: string, args: Record<string, unknown> = {}): Promise<T> {
  if (!session) throw new Error("MCP session not started");
  const result = (await session.client.callTool({ name, arguments: args })) as CallToolResult;
  const [item] = result.content;
  const text = item?.type === "text" ? item.text : "null";
  expect(result.isError ?? false, text).toBe(false);
  return JSON.parse(text) as T;
}

/** A hit every beat, around 97 BPM: the tempo swings by 3 %, and each hit is up to 8 ms off. */
function driftingHits(seconds: number): number[] {
  const hits: number[] = [];
  let time = 0.4;
  for (let i = 0; time < seconds - 0.4; ++i) {
    hits.push(time + 0.008 * Math.sin(i * 2.3));
    time += 60 / (97 * (1 + 0.03 * Math.sin((2 * Math.PI * time) / 97)));
  }
  return hits;
}

/** The first channel of a 32-bit float WAV file that the engine wrote. */
function firstChannel(path: string): Float32Array {
  const bytes = readFileSync(path);
  let at = 12;
  let channels = 0;
  while (bytes.toString("ascii", at, at + 4) !== "data") {
    if (bytes.toString("ascii", at, at + 4) === "fmt ") channels = bytes.readUInt16LE(at + 10);
    at += 8 + bytes.readUInt32LE(at + 4);
  }
  const frames = bytes.readUInt32LE(at + 4) / (4 * channels);
  return Float32Array.from({ length: frames }, (_, i) => bytes.readFloatLE(at + 8 + i * 4 * channels));
}

/** Time of the first step near `seconds` (30 ms on both sides) above 35 % of the largest one there. */
function hitTime(samples: Float32Array, seconds: number): number {
  const from = Math.max(1, Math.round((seconds - 0.03) * RATE));
  const near = Array.from(samples.subarray(from - 1, Math.round((seconds + 0.03) * RATE)));
  const steps = near.map((value, i) => Math.abs(value - (near[i - 1] ?? value)));
  const largest = Math.max(...steps);
  return (from - 1 + steps.findIndex((step) => step > 0.35 * largest)) / RATE;
}

it("T-134 AC4 an agent puts a drifting recording of 4:43 on the grid with one query and one call", async () => {
  const seconds = 283;
  const hits = driftingHits(seconds);
  const samples = new Float32Array(seconds * RATE);
  for (const [i, hit] of hits.entries()) {
    const start = Math.round(hit * RATE);
    const frequency = i % 2 === 0 ? 180 : 900;
    for (let n = 0; n < 0.2 * RATE; ++n)
      samples[start + n] = 0.7 * Math.exp((-30 * n) / RATE) * Math.cos((2 * Math.PI * frequency * n) / RATE);
  }
  const wav = join(folder, "live.wav");
  writeFileSync(wav, pcm16Wav(samples.length, RATE, [(frame) => samples[frame] ?? 0]));

  await call("new_project", { tempoBpm: 100 });
  const { track } = await call<{ track: { id: string } }>("create_track", { kind: "audio" });
  const { clip } = await call<{ clip: Clip }>("import_audio_clip", { trackId: track.id, filePath: wav, start: 4 });

  // The query. Its hits are numbered by the distance to the one before.
  const { transients } = await call<{ transients: { time: number; beat: number }[] }>("detect_transients", {
    clipId: clip.id,
  });
  expect(transients).toHaveLength(hits.length);
  let beat = 0;
  const markers = transients.map(({ time }, i) => {
    if (i > 0) beat += Math.round((time - (transients[i - 1]?.time ?? 0)) / (60 / 97));
    return { sourceTime: time, beat };
  });

  // The call.
  const set = await call<{ clip: Clip }>("set_warp_markers_clip", { clipId: clip.id, markers });
  expect(set.clip.warp?.markerCount).toBe(hits.length);

  const warpState = async (): Promise<string | undefined> =>
    (await call<Project>("get_project")).tracks[0]?.clips[0]?.warp?.state;
  await expect.poll(warpState, { timeout: 150_000, interval: 500 }).toBe("ready");
  const mix = join(folder, "mix.wav");
  await call("render_project", { path: mix, start: 0, end: 4 + hits.length, sampleRate: RATE });
  const rendered = firstChannel(mix);
  let worst = 0;
  for (let i = 0; i < hits.length; ++i) {
    const expected = (4 + i) * 0.6;
    worst = Math.max(worst, Math.abs(hitTime(rendered, expected) - expected) * 1000);
  }
  expect(worst).toBeLessThan(10);

  // One undo takes all of it back.
  await call("undo_edit");
  const undone = (await call<Project>("get_project")).tracks[0]?.clips[0];
  expect(undone).not.toHaveProperty("warp");
  expect(undone?.length).toBeCloseTo(clip.length, 6);
}, 240_000);
