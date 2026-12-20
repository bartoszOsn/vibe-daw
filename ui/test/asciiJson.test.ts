// T-096: the UI and the injected bridge script send JSON text with only ASCII characters to the desktop app, so
// non-ASCII text survives JUCE's Linux WebView backend. The app's decoder is tested with the same golden text in
// tests/unit/WebViewJsonTests.cpp.
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { runInNewContext } from "node:vm";
import { describe, expect, it } from "vitest";
import { toAsciiJson } from "../src/shell/asciiJson";

const uiDir = join(dirname(fileURLToPath(import.meta.url)), "..");

const titleEvent = { type: "title", title: "Piosenka żółw — Vibe DAW" };
/** Also in tests/unit/WebViewJsonTests.cpp. */
const titleEventJson = String.raw`{"type":"title","title":"Piosenka \u017c\u00f3\u0142w \u2014 Vibe DAW"}`;

const isAscii = (text: string): boolean => [...text].every((character) => character.charCodeAt(0) < 0x80);

interface Invocation {
  name: string;
  params: unknown[];
  resultId: number;
}

/** Runs app/bridge/vibeNativeBridge.js against a fake JUCE backend and returns what vibeNative.ping sent. */
async function bridgePingParams(nonce: string): Promise<{ params: unknown[]; reply: unknown }> {
  const script = readFileSync(join(uiDir, "..", "app", "bridge", "vibeNativeBridge.js"), "utf8");
  const invocations: Invocation[] = [];
  const listeners = new Map<string, (payload: unknown) => void>();
  const window: Record<string, unknown> = {
    __JUCE__: {
      backend: {
        addEventListener: (id: string, fn: (payload: unknown) => void) => listeners.set(id, fn),
        emitEvent: (id: string, payload: Invocation) => {
          if (id === "__juce__invoke") invocations.push(payload);
        },
      },
    },
  };
  runInNewContext(script, { window, console });
  const bridge = window.vibeNative as { ping(nonce: string): Promise<unknown> };
  const reply = bridge.ping(nonce);
  const call = invocations[0];
  if (call === undefined) throw new Error("ping did not invoke a native function");
  // The app answers with ASCII JSON text too (vibe/app/WebViewJson.h, encodeForWebView).
  listeners.get("__juce__complete")?.({
    promiseId: call.resultId,
    result: String.raw`{"pong":"\u017c\ud83c\udfb5"}`,
  });
  return { params: call.params, reply: await reply };
}

describe("T-096 ASCII JSON for the desktop bridge", () => {
  it("T-096 AC2 escapes a non-ASCII window title as \\uXXXX (golden shared with the C++ decoder)", () => {
    const json = toAsciiJson(titleEvent);
    expect(json).toBe(titleEventJson);
    expect(isAscii(json)).toBe(true);
    expect(JSON.parse(json)).toEqual(titleEvent);
  });

  it("T-096 escapes characters above U+FFFF as surrogate pairs and replaces lone surrogates", () => {
    expect(toAsciiJson("🎵")).toBe(String.raw`"\ud83c\udfb5"`);
    expect(toAsciiJson("a\ud800b")).toBe(String.raw`"a\ufffdb"`);
    expect(toAsciiJson({ path: "/tmp/\udc00" })).toBe(String.raw`{"path":"/tmp/\ufffd"}`);
    expect(toAsciiJson(undefined)).toBe("null");
    expect(toAsciiJson('plain "quoted" \\ text')).toBe(JSON.stringify('plain "quoted" \\ text'));
  });

  it("T-096 the bridge script encodes native function arguments and decodes results the same way", async () => {
    const nonce = "Piosenka żółw — 🎵";
    const { params, reply } = await bridgePingParams(nonce);
    expect(params).toEqual([toAsciiJson(nonce)]);
    expect(params.every((param) => typeof param === "string" && isAscii(param))).toBe(true);
    expect(reply).toEqual({ pong: "ż🎵" });
  });
});
