// T-066: the analysis tools (analyze_audio, audition_plugin) against a real headless engine through the real MCP
// server: description and statistics as text content, the spectrogram as MCP image content (image/png, base64).
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { MAX_SPECTROGRAM_IMAGE_BYTES } from "../src/analysisTools.js";
import { startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";

const PNG_SIGNATURE = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

type Content = CallToolResult["content"][number];
type ImageContent = Extract<Content, { type: "image" }>;
type TextContent = Extract<Content, { type: "text" }>;

function images(result: CallToolResult): ImageContent[] {
  return result.content.filter((item): item is ImageContent => item.type === "image");
}

function texts(result: CallToolResult): TextContent[] {
  return result.content.filter((item): item is TextContent => item.type === "text");
}

function firstText(result: CallToolResult): string {
  return texts(result)[0]?.text ?? JSON.stringify(result.content);
}

describe("T-066 analysis tools return the spectrogram as MCP image content", () => {
  let engine: RunningEngine | undefined;
  let session: McpSession | undefined;

  beforeAll(async () => {
    engine = await startEngine();
    session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
  });

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
  });

  async function tool(name: string, args: Record<string, unknown>): Promise<CallToolResult> {
    if (!session) throw new Error("MCP session not started");
    const result = (await session.client.callTool({ name, arguments: args })) as CallToolResult;
    expect(result.isError ?? false, firstText(result)).toBe(false);
    return result;
  }

  async function call<T>(name: string, args: Record<string, unknown>): Promise<T> {
    return JSON.parse(firstText(await tool(name, args))) as T;
  }

  /** A 4-bar project: one MIDI track with the built-in synth playing a few notes. */
  async function makeSong(): Promise<void> {
    const { track } = await call<{ track: { id: string } }>("create_track", { kind: "midi", name: "Keys" });
    await call("add_instrument_device", { trackId: track.id });
    const { clip } = await call<{ clip: { id: string } }>("create_midi_clip", {
      trackId: track.id,
      start: 0,
      length: 16,
    });
    await call("add_notes", {
      clipId: clip.id,
      notes: [
        { pitch: 36, start: 0, length: 8 },
        { pitch: 60, start: 0, length: 4 },
        { pitch: 64, start: 4, length: 4 },
        { pitch: 67, start: 8, length: 8 },
      ],
    });
  }

  /** AC1 + AC3 checks shared by both tools; returns the decoded PNG. */
  function expectDescriptionStatsAndImage(result: CallToolResult): Buffer {
    const structured = result.structuredContent as { description: string; spectrogram?: Record<string, unknown> };
    // One text item with the description, one with the remaining statistics as JSON.
    const text = texts(result);
    expect(text.map((item) => item.text)).toContain(structured.description);
    expect(text.filter((item) => item.text === structured.description)).toHaveLength(1);
    expect(structured.description.length).toBeGreaterThan(20);
    const stats = JSON.parse(text[1]?.text ?? "") as Record<string, unknown>;
    expect(stats).toHaveProperty("levels");
    expect(stats).toHaveProperty("spectrum");
    expect(stats).not.toHaveProperty("description");

    // Exactly one image: PNG bytes, not duplicated as base64 in the text or structured content.
    const image = images(result);
    expect(image).toHaveLength(1);
    expect(image[0]?.mimeType).toBe("image/png");
    const png = Buffer.from(image[0]?.data ?? "", "base64");
    expect(png.subarray(0, 8).equals(PNG_SIGNATURE)).toBe(true);
    expect(structured.spectrogram).toMatchObject({ width: 1024, height: 512, byteSize: png.length });
    expect(structured.spectrogram).not.toHaveProperty("base64");
    expect(text[1]?.text).not.toContain(image[0]?.data.slice(0, 64));
    return png;
  }

  it("T-066 AC1 AC3 analyze_audio returns the description, the stats and one PNG image of at most 1 MB", async () => {
    await makeSong();
    const result = await tool("analyze_audio", {}); // default: spectrogram on, 1024x512
    const png = expectDescriptionStatsAndImage(result);
    // AC3: the default-size image stays under the cap of 1 MB.
    expect(png.length).toBeLessThanOrEqual(MAX_SPECTROGRAM_IMAGE_BYTES);
    expect(png.length).toBeLessThanOrEqual(1_000_000);
    console.log(`T-066 analyze_audio default spectrogram: ${png.length} bytes`);

    // A custom size is passed through.
    const small = await tool("analyze_audio", { start: 0, end: 8, spectrogram: { width: 256, height: 128 } });
    expect(images(small)).toHaveLength(1);
    expect(small.structuredContent).toMatchObject({ spectrogram: { width: 256, height: 128 } });
  });

  it("T-066 AC2 analyze_audio with spectrogram: false returns no image item", async () => {
    const result = await tool("analyze_audio", { start: 0, end: 16, spectrogram: false });
    expect(images(result)).toHaveLength(0);
    const structured = result.structuredContent as { description: string };
    expect(firstText(result)).toBe(structured.description);
    expect(result.structuredContent).not.toHaveProperty("spectrogram");
  });

  it("T-066 AC1 AC3 audition_plugin returns the description, the stats and one PNG image of at most 1 MB", async () => {
    const result = await tool("audition_plugin", { pluginId: "synth" });
    const png = expectDescriptionStatsAndImage(result);
    expect(png.length).toBeLessThanOrEqual(1_000_000);
    console.log(`T-066 audition_plugin default spectrogram: ${png.length} bytes`);
  });

  it("T-066 AC2 audition_plugin with spectrogram: false returns no image item", async () => {
    const result = await tool("audition_plugin", { pluginId: "reverb", spectrogram: false });
    expect(images(result)).toHaveLength(0);
    expect(result.structuredContent).not.toHaveProperty("spectrogram");
    expect(result.structuredContent).toHaveProperty("reference");
  });

  it("T-066 engine errors of the analysis tools stay tool errors", async () => {
    if (!session) throw new Error("MCP session not started");
    const result = (await session.client.callTool({
      name: "analyze_audio",
      arguments: { start: 4, end: 2 },
    })) as CallToolResult;
    expect(result.isError).toBe(true);
    expect(firstText(result)).toContain("invalid_params");
  });
});
