// T-066 unit tests of the analysis tools' MCP shape (fake engine transport, no engine needed).
import { commandRegistry } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import { MAX_SPECTROGRAM_IMAGE_BYTES, spectrogramImageParams } from "../src/analysisTools.js";
import { callTool, type CommandTransport } from "../src/server.js";
import { buildTools, toolNameForCommand, type ToolDefinition, withToolNames } from "../src/tools.js";

const PNG_SIGNATURE = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];

function toolNamed(name: string): ToolDefinition {
  const tool = buildTools().find((t) => t.name === name);
  if (!tool) throw new Error(`tool ${name} missing`);
  return tool;
}

/** A fake engine that records the request and answers like analysis.analyze with a PNG of `pngBytes` bytes. */
function fakeEngine(pngBytes: number): { engine: CommandTransport; requests: { method: string; params: unknown }[] } {
  const requests: { method: string; params: unknown }[] = [];
  const png = Buffer.alloc(pngBytes, 7);
  Buffer.from(PNG_SIGNATURE).copy(png);
  const engine: CommandTransport = {
    request: (method, params) => {
      requests.push({ method, params });
      const spectrogramRequest = (params as { spectrogram?: { base64?: boolean } }).spectrogram;
      return Promise.resolve({
        target: "master",
        start: 0,
        end: 16,
        durationSeconds: 8,
        sampleRate: 48000,
        levels: { integratedLufs: -14 },
        spectrum: { bands: [] },
        description: "Integrated loudness -14.0 LUFS.",
        ...(spectrogramRequest
          ? {
              spectrogram: {
                path: "/tmp/vibe-analysis-x/spectrogram-1.png",
                width: 1024,
                height: 512,
                byteSize: pngBytes,
                ...(spectrogramRequest.base64 === true ? { base64: png.toString("base64") } : {}),
              },
            }
          : {}),
      });
    },
  };
  return { engine, requests };
}

describe("T-066 analysis tool names and schemas", () => {
  it("T-066 analysis.analyze is analyze_audio and analysis.audition is audition_plugin", () => {
    expect(toolNameForCommand("analysis.analyze")).toBe("analyze_audio");
    expect(toolNameForCommand("analysis.audition")).toBe("audition_plugin");
    expect(toolNamed("analyze_audio").command).toBe("analysis.analyze");
    expect(toolNamed("audition_plugin").command).toBe("analysis.audition");
  });

  it("T-066 the tool descriptions document the image content and its size cap", () => {
    for (const name of ["analyze_audio", "analyze_file", "audition_plugin"]) {
      const tool = toolNamed(name);
      expect(
        tool.description.startsWith(withToolNames(commandRegistry[tool.command as "analysis.analyze"].description)),
      ).toBe(true);
      expect(tool.description).toContain("image/png");
      expect(tool.description).toContain(`${MAX_SPECTROGRAM_IMAGE_BYTES} bytes`);
      expect(tool.description).toContain("1024 px per side");
      expect(tool.description).toContain("spectrogram is false");
    }
  });

  it("T-066 spectrogram input is true (default), false or {width, height} without base64", () => {
    for (const name of ["analyze_audio", "analyze_file", "audition_plugin"]) {
      const properties = toolNamed(name).inputSchema["properties"] as Record<string, Record<string, unknown>>;
      const spectrogram = properties["spectrogram"];
      expect(spectrogram?.["default"]).toBe(true);
      const variants = spectrogram?.["anyOf"] as Record<string, unknown>[];
      expect(variants[0]).toEqual({ type: "boolean" });
      expect(Object.keys(variants[1]?.["properties"] as object)).toEqual(["width", "height"]);
      expect(variants[1]?.["properties"]).toMatchObject({ width: { maximum: 1024 }, height: { maximum: 1024 } });
    }
    // Other tools keep the command's params schema unchanged.
    expect(toolNamed("get_transport").inputSchema).toEqual(commandRegistry["transport.get"].paramsSchema);
  });

  it("T-066 the MCP spectrogram argument maps to the engine's request with base64", () => {
    expect(spectrogramImageParams({})).toEqual({ spectrogram: { base64: true } });
    expect(spectrogramImageParams({ spectrogram: true })).toEqual({ spectrogram: { base64: true } });
    expect(spectrogramImageParams({ start: 0, end: 4, spectrogram: false })).toEqual({ start: 0, end: 4 });
    expect(spectrogramImageParams({ spectrogram: { width: 256 } })).toEqual({
      spectrogram: { width: 256, base64: true },
    });
    expect(spectrogramImageParams({ spectrogram: "big" })).toEqual({ spectrogram: "big" }); // engine rejects it
  });
});

describe("T-066 analysis tool results", () => {
  it("T-066 AC1 one image/png item with the PNG bytes and one text item with the description", async () => {
    const { engine, requests } = fakeEngine(2000);
    const result = await callTool(engine, toolNamed("analyze_audio"), {});
    expect(requests).toEqual([{ method: "analysis.analyze", params: { spectrogram: { base64: true } } }]);

    const images = result.content.filter((item) => item.type === "image");
    expect(images).toHaveLength(1);
    expect(images[0]).toMatchObject({ type: "image", mimeType: "image/png" });
    const data = images[0]?.type === "image" ? images[0].data : "";
    expect([...Buffer.from(data, "base64").subarray(0, 8)]).toEqual(PNG_SIGNATURE);

    const texts = result.content.flatMap((item) => (item.type === "text" ? [item.text] : []));
    expect(texts.filter((text) => text === "Integrated loudness -14.0 LUFS.")).toHaveLength(1);
    const stats = JSON.parse(texts[1] ?? "") as Record<string, unknown>;
    expect(stats["levels"]).toEqual({ integratedLufs: -14 });
    expect(stats["spectrogram"]).toEqual({
      path: "/tmp/vibe-analysis-x/spectrogram-1.png",
      width: 1024,
      height: 512,
      byteSize: 2000,
    });
    // structuredContent keeps the description but not the base64 bytes (they are the image item).
    expect(result.structuredContent).toMatchObject({ description: "Integrated loudness -14.0 LUFS." });
    expect(result.structuredContent?.["spectrogram"]).not.toHaveProperty("base64");
  });

  it("T-066 AC2 spectrogram: false requests no spectrogram and returns no image item", async () => {
    const { engine, requests } = fakeEngine(2000);
    const result = await callTool(engine, toolNamed("audition_plugin"), { pluginId: "synth", spectrogram: false });
    expect(requests).toEqual([{ method: "analysis.audition", params: { pluginId: "synth" } }]);
    expect(result.content.some((item) => item.type === "image")).toBe(false);
    expect(result.content[0]).toEqual({ type: "text", text: "Integrated loudness -14.0 LUFS." });
  });

  it("T-066 AC3 an image at the 1 MB cap is attached, a larger one is replaced by a note with its path", async () => {
    const atCap = await callTool(fakeEngine(MAX_SPECTROGRAM_IMAGE_BYTES).engine, toolNamed("analyze_audio"), {});
    expect(atCap.content.filter((item) => item.type === "image")).toHaveLength(1);
    expect(MAX_SPECTROGRAM_IMAGE_BYTES).toBeLessThanOrEqual(1_000_000);

    const over = await callTool(fakeEngine(MAX_SPECTROGRAM_IMAGE_BYTES + 1).engine, toolNamed("analyze_audio"), {});
    expect(over.isError ?? false).toBe(false);
    expect(over.content.some((item) => item.type === "image")).toBe(false);
    const last = over.content[over.content.length - 1];
    expect(last?.type === "text" ? last.text : "").toContain("/tmp/vibe-analysis-x/spectrogram-1.png");
    expect(last?.type === "text" ? last.text : "").toContain("not attached");
  });

  it("T-066 other tools keep the JSON text result", async () => {
    const engine: CommandTransport = { request: () => Promise.resolve({ tracks: [] }) };
    const result = await callTool(engine, toolNamed("list_tracks"), {});
    expect(result.content).toEqual([{ type: "text", text: JSON.stringify({ tracks: [] }) }]);
  });
});
