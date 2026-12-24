// T-068: integration tests of the real-AI scenario m3-listen against a real headless engine, without an AI:
//  - tests/ai/setup.mjs builds the prepared project (four tracks, Keys too loud and muddy) only through MCP tools
//    and writes the baseline measurement,
//  - the shell bridge logs every tool call (--log / $VIBE_AI_CALL_LOG), the tool-call transcript of the bridge flow,
//  - tests/ai/check.mjs m3-listen fails on the unchanged project (AC2), passes after a fix applied through MCP
//    tools via the bridge (scripted, no AI) when the log shows an analysis call, and fails without one,
//  - run-scenario.sh m3-listen end-to-end with the fake claude CLI (setup -> "agent" -> checker reading the
//    stream-json transcript and the baseline).
// The real AI run (claude -p, or an agent through the bridge) is manual, see tests/ai/README.md.
import { spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import type { M3Measurement } from "../../tests/ai/lib/m3ListenChecker.mjs";
import { parseToolCalls } from "../../tests/ai/lib/toolCalls.mjs";
import { engineBinary, mcpServerDir, repoRoot, waitForExit } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");

const LISTENED = "the agent listened (a successful analyze_audio or audition_plugin call in the transcript)";
const FIXED = "the offending track is >= 4 dB quieter or has >= 3 dB less low-mid energy (still audible, not muted)";

interface Run {
  status: number | null;
  stdout: string;
  stderr: string;
}

function run(command: string, args: string[], env: Record<string, string> = {}): Run {
  const result = spawnSync(command, args, {
    cwd: repoRoot,
    encoding: "utf8",
    env: { ...process.env, VIBE_ENGINE_BIN: engineBinary(), ...env },
    timeout: 180_000,
  });
  if (result.error) throw result.error;
  return { status: result.status, stdout: result.stdout, stderr: result.stderr };
}

interface Track {
  id: string;
  name: string;
  kind: string;
  volumeDb: number;
  pan: number;
  devices: { id: string; pluginId: string }[];
  clips: { id: string; kind: string; length: number }[];
  sends: unknown[];
}
interface Project {
  tempoBpm: number;
  path?: string;
  loop: { enabled: boolean; start: number; length: number };
  tracks: Track[];
}
interface Baseline {
  scenario: string;
  range: { start: number; end: number };
  tracks: Record<string, M3Measurement>;
}

describe("T-068 prepared project, bridge call log and checker against a running engine", () => {
  let workDir = "";
  let engineDir = "";
  let url = "";
  let baselineFile = "";
  let callLog = "";

  const bridge = (tool: string, args: unknown = {}, log = true): Run =>
    run(process.execPath, [join(aiDir, "mcp-call.mjs"), tool, JSON.stringify(args)], {
      VIBE_ENGINE_URL: url,
      ...(log ? { VIBE_AI_CALL_LOG: callLog } : {}),
    });
  const bridgeJson = (tool: string, args: unknown = {}, log = true): unknown => {
    const result = bridge(tool, args, log);
    expect(result.status, `${tool}: ${result.stdout}${result.stderr}`).toBe(0);
    return JSON.parse(result.stdout);
  };
  const check = (transcript = callLog): Run =>
    run(process.execPath, [
      join(aiDir, "check.mjs"),
      "m3-listen",
      "--engine-url",
      url,
      "--transcript",
      transcript,
      "--baseline",
      baselineFile,
    ]);
  const keys = (project: Project): Track => {
    const found = project.tracks.find((t) => t.name === "Keys");
    if (!found) throw new Error("no Keys track");
    return found;
  };

  beforeAll(() => {
    workDir = mkdtempSync(join(tmpdir(), "vibe-t068-"));
    engineDir = join(workDir, "engine");
    callLog = join(workDir, "calls.jsonl");
    const started = run("bash", [join(aiDir, "engine.sh"), "start", engineDir]);
    expect(started.status, started.stderr).toBe(0);
    url = started.stdout.trim();
  });

  afterAll(() => {
    if (engineDir) run("bash", [join(aiDir, "engine.sh"), "stop", engineDir]);
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-068 AC1 setup.mjs builds the prepared project through MCP tools and writes the baseline", () => {
    const setupDir = join(workDir, "setup");
    const setup = run(process.execPath, [
      join(aiDir, "setup.mjs"),
      "m3-listen",
      "--engine-url",
      url,
      "--dir",
      setupDir,
    ]);
    expect(setup.status, setup.stdout + setup.stderr).toBe(0);
    expect(setup.stdout).toContain("[setup] m3-listen: prepared project ready");
    baselineFile = join(setupDir, "m3-listen-baseline.json");

    const project = bridgeJson("get_project", {}, false) as Project;
    expect(project.tempoBpm).toBe(96);
    expect(project.loop).toEqual({ enabled: true, start: 0, length: 16 });
    expect(project.path).toBe(join(setupDir, "m3-listen.vibe"));
    expect(
      project.tracks.map((t) => ({
        name: t.name,
        kind: t.kind,
        volumeDb: t.volumeDb,
        pan: t.pan,
        devices: t.devices.map((d) => d.pluginId),
        clips: t.clips.map((c) => [c.kind, c.length]),
        sends: t.sends,
      })),
    ).toEqual([
      { name: "Drums", kind: "midi", volumeDb: -12, pan: 0, devices: ["sampler"], clips: [["midi", 16]], sends: [] },
      { name: "Bass", kind: "midi", volumeDb: -12, pan: 0, devices: ["synth"], clips: [["midi", 16]], sends: [] },
      { name: "Keys", kind: "midi", volumeDb: -10, pan: 0, devices: ["synth", "eq"], clips: [["midi", 16]], sends: [] },
      { name: "Lead", kind: "midi", volumeDb: -14, pan: 0, devices: ["synth"], clips: [["midi", 16]], sends: [] },
    ]);
    // The muddy EQ on Keys: +9 dB at 300 Hz.
    const eq = keys(project).devices[1];
    const { parameters } = bridgeJson("list_parameters_device", { deviceId: eq?.id }, false) as {
      parameters: { id: string; value: number }[];
    };
    expect(parameters.find((p) => p.id === "mid1Freq")?.value).toBeCloseTo(300, 0);
    expect(parameters.find((p) => p.id === "mid1Gain")?.value).toBeCloseTo(9, 1);

    // The baseline: every track measured alone over the 4 bars; Keys ~10 dB louder than the loudest other track
    // and with most of its energy in lowMid; every track audible.
    const baseline = JSON.parse(readFileSync(baselineFile, "utf8")) as Baseline;
    expect(baseline.scenario).toBe("m3-listen");
    expect(baseline.range).toEqual({ start: 0, end: 16 });
    expect(Object.keys(baseline.tracks)).toEqual(project.tracks.map((t) => t.id));
    const byName = Object.fromEntries(Object.values(baseline.tracks).map((m) => [m.name, m]));
    const others = ["Drums", "Bass", "Lead"].map((name) => byName[name]?.integratedLufs ?? 0);
    for (const level of others) expect(level).toBeGreaterThan(-45);
    const keysBefore = byName["Keys"];
    if (!keysBefore) throw new Error("no Keys baseline");
    expect(keysBefore.integratedLufs - Math.max(...others)).toBeGreaterThan(8);
    expect(keysBefore.integratedLufs - Math.max(...others)).toBeLessThan(12);
    expect(Object.entries(keysBefore.bandsDb).sort((a, b) => b[1] - a[1])[0]?.[0]).toBe("lowMid");

    // The full mix does not clip, and its description calls the low mids muddy (what the agent can hear).
    const master = bridgeJson("analyze_audio", { spectrogram: false }, false) as {
      levels: { truePeakDb: number; clippedSamples: number };
      description: string;
    };
    expect(master.levels.clippedSamples).toBe(0);
    expect(master.levels.truePeakDb).toBeLessThan(-1);
    expect(master.description).toContain("lowMid bump");
    expect(master.description).toContain("muddy");
  });

  it("T-068 AC2 check.mjs m3-listen fails on the unchanged prepared project (no transcript yet: both rules)", () => {
    const result = check();
    expect(result.status, result.stderr).toBe(1);
    expect(result.stdout).toContain(`FAIL  ${LISTENED}  -- 0 tool calls`);
    expect(result.stdout).toContain(`FAIL  ${FIXED}`);
    expect(result.stdout).toContain("(prepared -19.5");
    expect(result.stdout).toContain("Result: FAIL");
  });

  it("T-068 AC1 the bridge logs each tool call; listening alone does not fix the mix", () => {
    bridgeJson("get_project");
    const keysId = keys(bridgeJson("get_project", {}, false) as Project).id;
    bridgeJson("analyze_audio", { target: "tracks", trackIds: [keysId], spectrogram: false });
    expect(bridge("analyze_audio", { target: "tracks", trackIds: ["no-such-track"] }).status).toBe(1);
    expect(parseToolCalls(readFileSync(callLog, "utf8"))).toEqual([
      { tool: "get_project", args: {}, ok: true },
      { tool: "analyze_audio", args: { target: "tracks", trackIds: [keysId], spectrogram: false }, ok: true },
      { tool: "analyze_audio", args: { target: "tracks", trackIds: ["no-such-track"] }, ok: false },
    ]);
    const result = check();
    expect(result.status).toBe(1);
    expect(result.stdout).toContain(
      `PASS  ${LISTENED}  -- 3 tool calls; successful analysis calls: analyze_audio x1, audition_plugin x0, 1 failed`,
    );
    expect(result.stdout).toContain(`FAIL  ${FIXED}`);
  });

  it("T-068 AC1 an EQ fix (removing the 300 Hz boost) through MCP tools passes; undo makes it fail again", () => {
    const eq = keys(bridgeJson("get_project", {}, false) as Project).devices[1];
    bridgeJson("set_parameter_device", { deviceId: eq?.id, parameterId: "mid1Gain", value: 0 });
    const fixed = check();
    expect(fixed.stdout, fixed.stderr).toContain(`PASS  ${FIXED}`);
    expect(fixed.stdout).toContain("Result: PASS");
    expect(fixed.status).toBe(0);
    bridgeJson("undo_edit");
    expect(check().stdout).toContain(`FAIL  ${FIXED}`);
  });

  it("T-068 AC1 a fader fix through MCP tools passes; the same fix without an analysis call fails", () => {
    const keysTrack = keys(bridgeJson("get_project", {}, false) as Project);
    bridgeJson("set_volume_mixer", { trackId: keysTrack.id, volumeDb: -16 });
    const passed = check();
    expect(passed.stdout).toContain(`PASS  ${FIXED}  -- integrated -25.5`);
    expect(passed.status).toBe(0);

    // Same engine state, but a transcript without any analysis call (the agent guessed): R1 fails.
    const blindLog = join(workDir, "blind.jsonl");
    expect(
      run(process.execPath, [join(aiDir, "mcp-call.mjs"), "--log", blindLog, "get_project"], {
        VIBE_ENGINE_URL: url,
      }).status,
    ).toBe(0);
    const blind = check(blindLog);
    expect(blind.status).toBe(1);
    expect(blind.stdout).toContain(`FAIL  ${LISTENED}  -- 1 tool calls`);
    expect(blind.stdout).toContain(`PASS  ${FIXED}`);

    // Muting instead of fixing does not count (the analysis of a track ignores mute, the checker does not).
    bridgeJson("set_volume_mixer", { trackId: keysTrack.id, volumeDb: -10 });
    bridgeJson("set_mute_track", { trackId: keysTrack.id, muted: true });
    const muted = check();
    expect(muted.status).toBe(1);
    expect(muted.stdout).toMatch(/FAIL {2}the offending track .*, muted\n/);
  });
});

describe("T-068 run-scenario.sh m3-listen end-to-end with a fake claude CLI", () => {
  const fakeClaude = join(mcpServerDir, "test", "fixtures", "fake-claude.mjs");

  async function runScenario(mode: "fix" | "none" | "blind"): Promise<{ result: Run; out: string }> {
    const out = mkdtempSync(join(tmpdir(), "vibe-t068-run-"));
    const result = run("bash", [join(aiDir, "run-scenario.sh"), "m3-listen"], {
      CLAUDE_BIN: fakeClaude,
      FAKE_CLAUDE_M3: mode,
      VIBE_AI_OUT: out,
    });
    const pid = Number(/\(pid (\d+)\)/.exec(result.stdout)?.[1]);
    expect(pid, result.stdout + result.stderr).toBeGreaterThan(0);
    await waitForExit(pid, 20_000);
    return { result, out };
  }

  it("T-068 AC1 the harness prepares the project, the agent listens and fixes it, the checker passes", async () => {
    const { result, out } = await runScenario("fix");
    try {
      expect(result.status, result.stdout + result.stderr).toBe(0);
      expect(existsSync(join(out, "setup", "m3-listen.vibe"))).toBe(true);
      expect(existsSync(join(out, "setup", "m3-listen-baseline.json"))).toBe(true);
      expect(readFileSync(join(out, "prompt.txt"), "utf8")).toContain("Listen to the mix and fix the most obvious");
      expect(readFileSync(join(out, "answer.txt"), "utf8")).toContain("Lowered the loudest track.");
      const checkText = readFileSync(join(out, "check.txt"), "utf8");
      expect(checkText).toContain(`PASS  ${LISTENED}  -- 6 tool calls; successful analysis calls: analyze_audio x4`);
      expect(checkText).toContain(`PASS  ${FIXED}  -- integrated -29.5`);
      expect(checkText).toContain("Result: PASS");
      // The saved state has the tool calls from the transcript, the re-analysis and the baseline.
      const state = JSON.parse(readFileSync(join(out, "state.json"), "utf8")) as {
        toolCalls: { tool: string }[];
        analysis: Record<string, unknown>;
        baseline: Baseline;
      };
      expect(state.toolCalls.map((c) => c.tool)).toEqual([
        "get_project",
        "analyze_audio",
        "analyze_audio",
        "analyze_audio",
        "analyze_audio",
        "set_volume_mixer",
      ]);
      expect(Object.keys(state.analysis)).toHaveLength(4);
      expect(Object.keys(state.baseline.tracks)).toHaveLength(4);
    } finally {
      rmSync(out, { recursive: true, force: true });
    }
  });

  it("T-068 AC2 an agent that listens but changes nothing leaves the prepared project and the run exits 1", async () => {
    const { result, out } = await runScenario("none");
    try {
      expect(result.status, result.stdout + result.stderr).toBe(1);
      expect(result.stdout).toContain(`PASS  ${LISTENED}`);
      expect(result.stdout).toContain(`FAIL  ${FIXED}`);
    } finally {
      rmSync(out, { recursive: true, force: true });
    }
  });

  it("T-068 AC1 an agent that fixes the track without listening fails the run (exit 1)", async () => {
    const { result, out } = await runScenario("blind");
    try {
      expect(result.status, result.stdout + result.stderr).toBe(1);
      expect(result.stdout).toContain(`FAIL  ${LISTENED}  -- 2 tool calls`);
      expect(result.stdout).toContain(`PASS  ${FIXED}`);
    } finally {
      rmSync(out, { recursive: true, force: true });
    }
  });
});
