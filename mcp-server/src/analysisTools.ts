// T-066: MCP shape of the analysis ("ears") tools analysis.analyze and analysis.audition.
//
// The engine returns the spectrogram as a file path (and, on request, base64 PNG bytes inside the JSON result).
// For MCP the server asks the engine for the bytes and returns them as MCP `image` content (image/png), so the
// model sees the picture; the plain-English description is a text item of its own and the remaining statistics
// are a second text item (JSON). Input: `spectrogram` is true (default), false (no image) or {width, height}.
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import type { JsonSchema } from "@vibe-daw/schema";

/** Engine commands whose MCP tools return the spectrogram as image content. */
export const SPECTROGRAM_IMAGE_COMMANDS: ReadonlySet<string> = new Set(["analysis.analyze", "analysis.audition"]);

/**
 * Largest PNG (decoded bytes) attached as image content. The engine caps each side at 1024 px; a busy 1024x1024
 * image can still exceed this, and is then replaced by a text note with the file path.
 */
export const MAX_SPECTROGRAM_IMAGE_BYTES = 1_000_000;

/** Appended to the command description of the analysis tools (the MCP result shape and the image size cap). */
export const SPECTROGRAM_IMAGE_NOTE =
  "\n\nMCP result: a text item with the plain-English description, a text item with the remaining statistics as " +
  "JSON (the full result is also in structuredContent), and, unless spectrogram is false, the spectrogram as an " +
  "image item (image/png): time left to right, 20 Hz (bottom) to 20 kHz (top) on a log axis, level as colour " +
  "(black = -100 dBFS or below, pale yellow = 0 dBFS). Image size cap: at most 1024 px per side and at most " +
  `${MAX_SPECTROGRAM_IMAGE_BYTES} bytes of PNG (the default 1024x512 stays well below); a larger PNG is not attached, ` +
  "a text item names its file path instead (ask for a smaller width/height). The spectrogram adds rendering time " +
  "for long ranges; pass spectrogram: false when only the numbers matter.";

function record(value: unknown): Record<string, unknown> | undefined {
  return typeof value === "object" && value !== null && !Array.isArray(value)
    ? (value as Record<string, unknown>)
    : undefined;
}

/**
 * The MCP input schema of an analysis tool: the engine's `spectrogram` request object (with its `base64` flag,
 * which the server always sets) becomes `true | false | {width, height}`, default true.
 */
export function spectrogramImageInputSchema(paramsSchema: JsonSchema & { type: "object" }): JsonSchema & {
  type: "object";
} {
  const properties = record(paramsSchema["properties"]) ?? {};
  const request = record(properties["spectrogram"]);
  const requestProperties = record(request?.["properties"]) ?? {};
  const sizeProperties = Object.fromEntries(
    Object.entries(requestProperties).filter(([name]) => name === "width" || name === "height"),
  );
  return {
    ...paramsSchema,
    properties: {
      ...properties,
      spectrogram: {
        description:
          "Spectrogram image of the analysed audio, returned as MCP image content (image/png). true (default): " +
          "1024x512 px; false: no image (faster); {width, height}: a custom size, each side at most 1024 px.",
        anyOf: [
          { type: "boolean" },
          { type: "object", properties: sizeProperties, additionalProperties: false, title: "SpectrogramSize" },
        ],
        default: true,
      },
    },
  };
}

/** Engine params for an analysis tool call: the MCP `spectrogram` argument mapped to the engine request. */
export function spectrogramImageParams(args: Record<string, unknown>): Record<string, unknown> {
  const { spectrogram, ...rest } = args;
  if (spectrogram === false) return rest;
  if (spectrogram === undefined || spectrogram === true) return { ...rest, spectrogram: { base64: true } };
  const size = record(spectrogram);
  // Anything else is forwarded unchanged, so the engine reports it as invalid_params with its path.
  return { ...rest, spectrogram: size ? { ...size, base64: true } : spectrogram };
}

/** The MCP tool result of an analysis command: description text, statistics JSON text and the spectrogram image. */
export function spectrogramImageResult(result: unknown): CallToolResult {
  const object = record(result);
  if (!object) return { content: [{ type: "text", text: JSON.stringify(result, null, 2) }] };

  const structured: Record<string, unknown> = { ...object };
  const spectrogram = record(object["spectrogram"]);
  let base64: string | undefined;
  if (spectrogram) {
    const { base64: bytes, ...withoutBytes } = spectrogram;
    if (typeof bytes === "string") base64 = bytes;
    structured["spectrogram"] = withoutBytes;
  }
  const { description, ...stats } = structured;

  const content: CallToolResult["content"] = [];
  if (typeof description === "string") content.push({ type: "text", text: description });
  content.push({ type: "text", text: JSON.stringify(typeof description === "string" ? stats : structured, null, 2) });
  if (base64 !== undefined) {
    const byteSize = Buffer.byteLength(base64, "base64");
    if (byteSize <= MAX_SPECTROGRAM_IMAGE_BYTES) {
      content.push({ type: "image", data: base64, mimeType: "image/png" });
    } else {
      const path = typeof spectrogram?.["path"] === "string" ? spectrogram["path"] : "(unknown)";
      content.push({
        type: "text",
        text:
          `The spectrogram PNG is ${byteSize} bytes, over the ${MAX_SPECTROGRAM_IMAGE_BYTES}-byte limit for images ` +
          `in tool results, so it is not attached. It is saved at ${path}; ask for a smaller width/height to see it.`,
      });
    }
  }
  return { content, structuredContent: structured };
}
