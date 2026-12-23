// T-068: unit tests of the real-AI scenario checker tests/ai/lib/m3ListenChecker.mjs (scenario
// tests/ai/m3-listen.md) and of the tool-call transcript parser tests/ai/lib/toolCalls.mjs.
// No engine: the checker is a pure function over { project, analysis, baseline, toolCalls }. The two states were
// recorded from a real engine with `node tests/ai/check.mjs m3-listen --transcript <bridge log> --baseline
// <setup baseline> --save <file>` (kept out of tests/ai so an agent running the scenario does not find them):
//  - test/fixtures/ai-m3-listen-initial.json: the unchanged prepared project (tests/ai/setup.mjs m3-listen),
//    after a bridge session that called get_project and analyze_audio (the agent listened but fixed nothing),
//  - test/fixtures/ai-m3-listen-pass.json: the same project after the fix was applied through a command (Keys
//    fader -10 -> -16 dB via the bridge, scripted, no AI).
// aiM3Scenario.integration.test.ts checks the same verdicts against the live engine.
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { describe, expect, it } from "vitest";
import type { CheckResult } from "../../tests/ai/lib/m1LoopChecker.mjs";
import type { M2Track } from "../../tests/ai/lib/m2MixChecker.mjs";
import { checkM3Listen, type M3Measurement, type M3State } from "../../tests/ai/lib/m3ListenChecker.mjs";
import { bridgeCallLine, parseToolCalls } from "../../tests/ai/lib/toolCalls.mjs";
import { mcpServerDir, repoRoot } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");
const fixtures = join(mcpServerDir, "test", "fixtures");

const CHECKS = {
  listened: "the agent listened (a successful analyze_audio or audition_plugin call in the transcript)",
  fixed: "the offending track is >= 4 dB quieter or has >= 3 dB less low-mid energy (still audible, not muted)",
};

const load = (name: string): M3State => JSON.parse(readFileSync(join(fixtures, name), "utf8")) as M3State;
const initialState = (): M3State => load("ai-m3-listen-initial.json");
const passState = (): M3State => load("ai-m3-listen-pass.json");

function track(state: M3State, name: string): M2Track {
  const found = state.project.tracks.find((t) => t.name === name);
  if (!found) throw new Error(`no track ${name}`);
  return found;
}
const keys = (state: M3State): M2Track => track(state, "Keys");
function measurement(state: M3State, trackId: string): M3Measurement {
  const found = state.analysis?.[trackId];
  if (!found) throw new Error(`no analysis of ${trackId}`);
  return found;
}
function baselineOf(state: M3State, name: string): M3Measurement {
  const found = Object.values(state.baseline?.tracks ?? {}).find((m) => m.name === name);
  if (!found) throw new Error(`no baseline of ${name}`);
  return found;
}
/** Sets the Keys measurement after the run relative to the baseline (level and lowMid drops in dB). */
function setKeysDrop(state: M3State, levelDropDb: number, lowMidDropDb: number): void {
  const before = baselineOf(state, "Keys");
  const after = measurement(state, keys(state).id);
  after.integratedLufs = before.integratedLufs - levelDropDb;
  after.bandsDb = { ...after.bandsDb, lowMid: (before.bandsDb["lowMid"] ?? 0) - lowMidDropDb };
}

const failed = (result: CheckResult): string[] => result.checks.filter((c) => !c.ok).map((c) => c.name);
const detailOf = (result: CheckResult, name: string): string =>
  result.checks.find((c) => c.name === name)?.detail ?? "";

describe("T-068 m3-listen checker", () => {
  it("T-068 AC2 the checker fails on the unchanged prepared project", () => {
    const state = initialState();
    // The fixture really is the prepared project: four MIDI tracks, Keys with a synth and the muddy EQ.
    expect(state.project.tracks.map((t) => [t.name, t.kind, t.volumeDb, t.devices.map((d) => d.pluginId)])).toEqual([
      ["Drums", "midi", -12, ["sampler"]],
      ["Bass", "midi", -12, ["synth"]],
      ["Keys", "midi", -10, ["synth", "eq"]],
      ["Lead", "midi", -14, ["synth"]],
    ]);
    // In the baseline Keys is about 10 dB louder than the loudest other track and has its most energy in lowMid.
    const keysBefore = baselineOf(state, "Keys");
    const others = ["Drums", "Bass", "Lead"].map((name) => baselineOf(state, name).integratedLufs);
    expect(keysBefore.integratedLufs - Math.max(...others)).toBeGreaterThan(9);
    const loudestBand = Object.entries(keysBefore.bandsDb).sort((a, b) => b[1] - a[1])[0]?.[0];
    expect(loudestBand).toBe("lowMid");
    // Unchanged: the re-analysis equals the baseline.
    expect(measurement(state, keys(state).id)).toEqual(keysBefore);

    const result = checkM3Listen(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toEqual([CHECKS.fixed]);
    expect(detailOf(result, CHECKS.fixed)).toBe(
      "integrated -19.53 LUFS (prepared -19.53, 0 dB), lowMid -24.7 dB (prepared -24.7, 0 dB)",
    );
  });

  it("T-068 AC2 the checker fails every rule on the prepared project without a transcript", () => {
    const state = initialState();
    delete state.toolCalls;
    const result = checkM3Listen(state);
    expect(failed(result)).toEqual([CHECKS.listened, CHECKS.fixed]);
    expect(detailOf(result, CHECKS.listened)).toBe("no transcript given (check.mjs --transcript <file>)");
  });

  it("T-068 AC1 the project fixed through a command (Keys fader -6 dB) passes after listening", () => {
    const result = checkM3Listen(passState());
    expect(failed(result)).toEqual([]);
    expect(result.ok).toBe(true);
    expect(result.checks.map((c) => c.name)).toEqual(Object.values(CHECKS));
    expect(detailOf(result, CHECKS.listened)).toBe(
      "3 tool calls; successful analysis calls: analyze_audio x1, audition_plugin x0",
    );
    expect(detailOf(result, CHECKS.fixed)).toBe(
      "integrated -25.53 LUFS (prepared -19.53, -6 dB), lowMid -30.7 dB (prepared -24.7, -6 dB)",
    );
  });

  describe("T-068 AC1 listened rule (analysis tool in the transcript)", () => {
    it("fails when no analysis tool was called, even though the fix is right", () => {
      const state = passState();
      state.toolCalls = (state.toolCalls ?? []).filter((c) => c.tool !== "analyze_audio");
      const result = checkM3Listen(state);
      expect(failed(result)).toEqual([CHECKS.listened]);
      expect(detailOf(result, CHECKS.listened)).toBe(
        "2 tool calls; successful analysis calls: analyze_audio x0, audition_plugin x0",
      );
    });

    it("fails with an empty transcript", () => {
      const state = passState();
      state.toolCalls = [];
      expect(failed(checkM3Listen(state))).toEqual([CHECKS.listened]);
    });

    it("fails when every analysis call returned an error", () => {
      const state = passState();
      state.toolCalls = [{ tool: "analyze_audio", args: { trackIds: ["x"] }, ok: false }];
      const result = checkM3Listen(state);
      expect(failed(result)).toEqual([CHECKS.listened]);
      expect(detailOf(result, CHECKS.listened)).toContain("1 failed");
    });

    it("passes with audition_plugin only", () => {
      const state = passState();
      state.toolCalls = [{ tool: "audition_plugin", args: { pluginId: "eq" }, ok: true }];
      expect(checkM3Listen(state).ok).toBe(true);
    });

    it("does not count other read tools (get_meters_mixer, render_project) as listening", () => {
      const state = passState();
      state.toolCalls = [
        { tool: "get_meters_mixer", args: {}, ok: true },
        { tool: "render_project", args: {}, ok: true },
      ];
      expect(failed(checkM3Listen(state))).toEqual([CHECKS.listened]);
    });
  });

  describe("T-068 AC1 fixed rule (re-analysis of the offending track)", () => {
    it.each([
      ["nothing changed", 0, 0, false],
      ["3.9 dB quieter, 2.9 dB less low-mid", 3.9, 2.9, false],
      ["4 dB quieter (boundary)", 4, 0, true],
      ["only the low-mid cut by 2.9 dB", 0.5, 2.9, false],
      ["only the low-mid cut by 3 dB (boundary)", 0.5, 3, true],
      ["an EQ cut: 1.5 dB quieter, 9 dB less low-mid", 1.5, 9, true],
      ["louder", -3, -3, false],
    ])("%s -> pass = %s", (_label, levelDrop, lowMidDrop, ok) => {
      const state = passState();
      setKeysDrop(state, levelDrop, lowMidDrop);
      expect(failed(checkM3Listen(state))).toEqual(ok ? [] : [CHECKS.fixed]);
    });

    it("fails when the track is muted instead of fixed", () => {
      const state = initialState();
      keys(state).muted = true;
      const result = checkM3Listen(state);
      expect(failed(result)).toEqual([CHECKS.fixed]);
      expect(detailOf(result, CHECKS.fixed)).toMatch(/, muted$/);
    });

    it("fails when the track is silenced (fader at -inf: below -60 LUFS)", () => {
      const state = passState();
      measurement(state, keys(state).id).integratedLufs = -160;
      const result = checkM3Listen(state);
      expect(failed(result)).toEqual([CHECKS.fixed]);
      expect(detailOf(result, CHECKS.fixed)).toMatch(/, silenced$/);
    });

    it("fails when another track was lowered instead (the drums)", () => {
      const state = initialState();
      const drums = track(state, "Drums");
      measurement(state, drums.id).integratedLufs -= 10;
      expect(failed(checkM3Listen(state))).toEqual([CHECKS.fixed]);
    });

    it("fails when the offending track was deleted or renamed", () => {
      const state = passState();
      keys(state).name = "Piano";
      const result = checkM3Listen(state);
      expect(failed(result)).toEqual([CHECKS.fixed]);
      expect(detailOf(result, CHECKS.fixed)).toBe(
        'expected exactly one track named "Keys", found 0 (tracks: "Drums", "Bass", "Piano", "Lead")',
      );
    });

    it("finds the offending track case-insensitively", () => {
      const state = passState();
      keys(state).name = " keys ";
      expect(checkM3Listen(state).ok).toBe(true);
    });

    it("fails without a baseline", () => {
      const state = passState();
      delete state.baseline;
      const result = checkM3Listen(state);
      expect(failed(result)).toEqual([CHECKS.fixed]);
      expect(detailOf(result, CHECKS.fixed)).toBe("no baseline of the prepared project (check.mjs --baseline <file>)");
    });

    it("fails without a re-analysis of the track", () => {
      const state = passState();
      delete state.analysis;
      expect(detailOf(checkM3Listen(state), CHECKS.fixed)).toBe(`no analysis of track ${keys(state).id} after the run`);
    });
  });
});

describe("T-068 tool calls from a transcript (toolCalls.mjs)", () => {
  const streamJson = [
    { type: "system", subtype: "init", tools: ["mcp__vibe-daw__analyze_audio"] },
    {
      type: "assistant",
      message: {
        content: [
          { type: "text", text: "Let me listen." },
          { type: "tool_use", id: "u1", name: "mcp__vibe-daw__get_project", input: {} },
          { type: "tool_use", id: "u2", name: "mcp__vibe-daw__analyze_audio", input: { target: "master" } },
        ],
      },
    },
    {
      type: "user",
      message: {
        content: [
          { type: "tool_result", tool_use_id: "u1", content: "{}" },
          { type: "tool_result", tool_use_id: "u2", is_error: false, content: [{ type: "text", text: "ok" }] },
        ],
      },
    },
    {
      type: "assistant",
      message: {
        content: [
          { type: "tool_use", id: "u3", name: "mcp__vibe-daw__audition_plugin", input: { pluginId: "x" } },
          { type: "tool_use", id: "u4", name: "mcp__other__analyze_audio", input: {} },
          { type: "tool_use", id: "u5", name: "mcp__vibe-daw__set_volume_mixer", input: { volumeDb: -6 } },
        ],
      },
    },
    { type: "user", message: { content: [{ type: "tool_result", tool_use_id: "u3", is_error: true }] } },
    { type: "result", subtype: "success", result: "done" },
  ]
    .map((event) => JSON.stringify(event))
    .join("\n");

  it("T-068 AC1 reads vibe-daw tool calls and their success from a claude stream-json transcript", () => {
    expect(parseToolCalls(`\uFEFF${streamJson}\nnot json\n`)).toEqual([
      { tool: "get_project", args: {}, ok: true },
      { tool: "analyze_audio", args: { target: "master" }, ok: true },
      { tool: "audition_plugin", args: { pluginId: "x" }, ok: false },
      // no tool_result (interrupted run): not ok
      { tool: "set_volume_mixer", args: { volumeDb: -6 }, ok: false },
    ]);
  });

  it("T-068 AC1 reads the shell bridge's call log", () => {
    const log = [
      bridgeCallLine("get_project", {}, false),
      bridgeCallLine("analyze_audio", { target: "tracks", trackIds: ["1"] }, false),
      bridgeCallLine("set_volume_mixer", { trackId: "1" }, true),
    ].join("\r\n");
    expect(parseToolCalls(log)).toEqual([
      { tool: "get_project", args: {}, ok: true },
      { tool: "analyze_audio", args: { target: "tracks", trackIds: ["1"] }, ok: true },
      { tool: "set_volume_mixer", args: { trackId: "1" }, ok: false },
    ]);
    expect(JSON.parse(bridgeCallLine("x", {}, false, new Date(0)))).toEqual({
      type: "bridge_call",
      tool: "x",
      args: {},
      isError: false,
      time: "1970-01-01T00:00:00.000Z",
    });
  });
});

describe("T-068 check.mjs m3-listen on a saved state (no engine)", () => {
  function checkFile(state: M3State, transcript?: string): { status: number | null; stdout: string } {
    const dir = mkdtempSync(join(tmpdir(), "vibe-t068-"));
    try {
      const file = join(dir, "state.json");
      writeFileSync(file, JSON.stringify(state));
      const args = [join(aiDir, "check.mjs"), "m3-listen", "--state", file];
      if (transcript !== undefined) {
        writeFileSync(join(dir, "transcript.jsonl"), transcript);
        args.push("--transcript", join(dir, "transcript.jsonl"));
      }
      const result = spawnSync(process.execPath, args, { encoding: "utf8" });
      return { status: result.status, stdout: result.stdout };
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  it("T-068 AC2 exits 1 and prints FAIL for the unchanged prepared project", () => {
    const { status, stdout } = checkFile(initialState());
    expect(status).toBe(1);
    expect(stdout).toContain(`PASS  ${CHECKS.listened}`);
    expect(stdout).toContain(`FAIL  ${CHECKS.fixed}`);
    expect(stdout).toContain("Result: FAIL");
  });

  it("T-068 AC1 exits 0 and prints PASS for the fixed project", () => {
    const { status, stdout } = checkFile(passState());
    expect(stdout).toContain("Result: PASS");
    expect(status).toBe(0);
  });

  it("T-068 AC1 --transcript replaces the saved tool calls: a transcript without analysis fails", () => {
    const { status, stdout } = checkFile(passState(), bridgeCallLine("set_volume_mixer", {}, false));
    expect(status).toBe(1);
    expect(stdout).toContain(`FAIL  ${CHECKS.listened}  -- 1 tool calls`);
  });
});

describe("T-068 prompt of m3-listen", () => {
  it("T-068 AC1 sends the request without revealing the problem or the track", () => {
    const result = spawnSync(process.execPath, [join(aiDir, "prompt.mjs"), "m3-listen"], { encoding: "utf8" });
    expect(result.status).toBe(0);
    expect(result.stdout).toContain("Listen to the mix and fix the most obvious problem.");
    for (const secret of ["Keys", "keys", "loud", "mud", "Hz", "EQ", "analy", "Expected result"])
      expect(result.stdout).not.toContain(secret);
  });

  it("T-068 the bridge prompt inlines the call log path", () => {
    const result = spawnSync(process.execPath, [join(aiDir, "prompt.mjs"), "m3-listen", "--bridge"], {
      encoding: "utf8",
      env: { ...process.env, VIBE_ENGINE_URL: "ws://127.0.0.1:1", VIBE_AI_CALL_LOG: "/tmp/run dir/calls.jsonl" },
    });
    expect(result.status).toBe(0);
    expect(result.stdout).toContain(
      `VIBE_ENGINE_URL=ws://127.0.0.1:1 VIBE_AI_CALL_LOG='/tmp/run dir/calls.jsonl' node ${join(aiDir, "mcp-call.mjs")} --list`,
    );
  });
});
