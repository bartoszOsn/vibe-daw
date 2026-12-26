// T-149: files that are not in the project (analyze_file, get_sample_peaks and the preview tools) against a real
// headless engine through the real MCP server, also with a `--read-only` one.
import { mkdirSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";
import { pcm16Wav } from "./wav.js";

/** A mono 16-bit WAV file with a sine. */
function sineWav(frequency: number, seconds: number): Buffer {
  return pcm16Wav(seconds * 44_100, 44_100, [(frame) => 0.5 * Math.sin((2 * Math.PI * frequency * frame) / 44_100)]);
}

describe("T-149 tools for files that are not in the project", () => {
  let engine: RunningEngine | undefined;
  let full: McpSession | undefined;
  let readOnly: McpSession | undefined;
  const folder = mkdtempSync(join(tmpdir(), "vibe-t149-"));
  const samples = join(folder, "samples");
  const inside = join(samples, "bass.wav");
  const outside = join(folder, "private.wav");

  beforeAll(async () => {
    mkdirSync(samples);
    writeFileSync(inside, sineWav(110, 20));
    writeFileSync(outside, sineWav(440, 1));
    engine = await startEngine();
    full = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
    readOnly = await startMcp({ args: ["--read-only"], env: { VIBE_ENGINE_URL: engine.url } });
  });

  afterAll(async () => {
    await readOnly?.close();
    await full?.close();
    await engine?.stop();
    rmSync(folder, { recursive: true, force: true });
  });

  async function call(session: McpSession | undefined, name: string, args: Record<string, unknown> = {}) {
    if (!session) throw new Error("MCP session not started");
    return (await session.client.callTool({ name, arguments: args })) as CallToolResult;
  }

  async function result(session: McpSession | undefined, name: string, args: Record<string, unknown> = {}) {
    const answer = await call(session, name, args);
    expect(answer.isError ?? false, JSON.stringify(answer.content).slice(0, 500)).toBe(false);
    return { ...answer, structured: answer.structuredContent as Record<string, unknown> };
  }

  it("T-149 analyze_file describes any file for a full connection, with a picture", async () => {
    const answer = await result(full, "analyze_file", { filePath: outside });
    expect(answer.structured).toMatchObject({ pitch: { note: "A4" }, file: { channels: 1, sampleRate: 44_100 } });
    expect(answer.structured["description"]).toContain("Pitch: A4");
    expect(answer.content.filter((item) => item.type === "image")).toHaveLength(1);
  });

  it("T-149 AC3 a read-only server reads only the sample folders", async () => {
    const tools = ["analyze_file", "get_sample_peaks", "start_sample_preview"];
    for (const name of tools) {
      const refused = await call(readOnly, name, { filePath: inside });
      expect(refused.isError, name).toBe(true);
      expect(JSON.stringify(refused.content)).toContain("permission_denied");
    }
    await result(full, "add_sample_folder", { path: samples });
    for (const name of tools) await result(readOnly, name, { filePath: inside });
    if (process.platform !== "win32") symlinkSync(outside, join(samples, "link.wav"));
    for (const name of tools)
      for (const filePath of [outside, join(samples, "link.wav")])
        expect((await call(readOnly, name, { filePath })).isError, `${name} ${filePath}`).toBe(true);
  });

  it("T-149 AC1 a preview starts, reports its position and stops", async () => {
    const { structured } = await result(full, "start_sample_preview", { filePath: inside, volumeDb: -20 });
    const { structured: playing } = await result(readOnly, "get_sample_preview");
    expect(playing["preview"]).toMatchObject({ previewId: structured["previewId"], lengthSeconds: 20 });
    expect((await result(full, "stop_sample_preview")).structured).toEqual({ stopped: true });
    expect((await result(full, "get_sample_preview")).structured).toEqual({});
  });
});
