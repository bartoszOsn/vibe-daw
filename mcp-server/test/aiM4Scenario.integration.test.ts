// T-088: integration tests of the real-AI scenario m4-versions against a real headless engine, without an AI:
//  - tests/ai/setup.mjs builds the prepared project (verse + chorus on three tracks, saved, no versions) only
//    through MCP tools, creates the export folder and writes the baseline with the export path,
//  - tests/ai/check.mjs m4-versions fails on the prepared project and without the "after" version (AC2), passes
//    after the requested steps were applied through MCP tools via the bridge (scripted, no AI), and fails for a
//    192 kbps MP3, for automation changed after saving "after" and while the project is switched to "before",
//  - run-scenario.sh m4-versions end-to-end with the fake claude CLI (setup -> "agent" -> checker reading the
//    engine, the transcript and the MP3 at the baseline's export path).
// The real AI run (claude -p, or an agent through the bridge) is manual, see tests/ai/README.md.
import { spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, rmSync, statSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { M4_CHECK_NAMES as CHECKS } from "../../tests/ai/lib/m4VersionsChecker.mjs";
import { engineBinary, mcpServerDir, repoRoot, waitForExit } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");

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
  devices: { id: string; pluginId: string }[];
  clips: { id: string; name: string; start: number; length: number }[];
  automation: unknown[];
}
interface Project {
  tempoBpm: number;
  path?: string;
  loop: { enabled: boolean };
  tracks: Track[];
}
interface Baseline {
  scenario: string;
  exportPath: string;
  chorus: { start: number; end: number };
  riseRange: { start: number; end: number };
}

const line = (ok: boolean, name: string): string => `${ok ? "PASS" : "FAIL"}  ${name}`;

describe("T-088 prepared project and checker against a running engine", () => {
  let workDir = "";
  let engineDir = "";
  let setupDir = "";
  let url = "";
  let baselineFile = "";
  let exportPath = "";

  const bridgeJson = (tool: string, args: unknown = {}): unknown => {
    const result = run(process.execPath, [join(aiDir, "mcp-call.mjs"), tool, JSON.stringify(args)], {
      VIBE_ENGINE_URL: url,
    });
    expect(result.status, `${tool}: ${result.stdout}${result.stderr}`).toBe(0);
    return JSON.parse(result.stdout);
  };
  const check = (): Run =>
    run(process.execPath, [
      join(aiDir, "check.mjs"),
      "m4-versions",
      "--engine-url",
      url,
      "--baseline",
      baselineFile,
      "--save",
      join(workDir, "state.json"),
    ]);
  const chords = (): Track => {
    const found = (bridgeJson("get_project") as Project).tracks.find((t) => t.name === "Chords");
    if (!found) throw new Error("no Chords track");
    return found;
  };
  const rise = (trackId: string, from: number, to: number): unknown =>
    bridgeJson("set_points_automation", {
      trackId,
      target: "volume",
      points: [
        { beat: 24, value: from },
        { beat: 32, value: to },
      ],
    });
  const exportMp3 = (bitrate: number): unknown =>
    bridgeJson("export_audio", { path: exportPath, format: "mp3", bitrate });

  beforeAll(() => {
    workDir = mkdtempSync(join(tmpdir(), "vibe-t088-"));
    engineDir = join(workDir, "engine");
    setupDir = join(workDir, "setup");
    const started = run("bash", [join(aiDir, "engine.sh"), "start", engineDir]);
    expect(started.status, started.stderr).toBe(0);
    url = started.stdout.trim();
  });

  afterAll(() => {
    if (engineDir) run("bash", [join(aiDir, "engine.sh"), "stop", engineDir]);
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-088 AC1 setup.mjs builds the prepared project with a marked chorus and writes the export path", () => {
    const setup = run(process.execPath, [
      join(aiDir, "setup.mjs"),
      "m4-versions",
      "--engine-url",
      url,
      "--dir",
      setupDir,
    ]);
    expect(setup.status, setup.stdout + setup.stderr).toBe(0);
    expect(setup.stdout).toContain("[setup] m4-versions: prepared project ready");
    baselineFile = join(setupDir, "m4-versions-baseline.json");

    const project = bridgeJson("get_project") as Project;
    expect(project.tempoBpm).toBe(100);
    expect(project.loop.enabled).toBe(false);
    expect(project.path).toBe(join(setupDir, "m4-versions.vibe"));
    expect(
      project.tracks.map((t) => ({
        name: t.name,
        kind: t.kind,
        volumeDb: t.volumeDb,
        devices: t.devices.map((d) => d.pluginId),
        clips: t.clips.map((c) => [c.name, c.start, c.length]),
        automation: t.automation,
      })),
    ).toEqual(
      [
        ["Drums", "sampler"],
        ["Bass", "synth"],
        ["Chords", "synth"],
      ].map(([name, plugin]) => ({
        name,
        kind: "midi",
        volumeDb: -6,
        devices: [plugin],
        clips: [
          ["Verse", 0, 16],
          ["Chorus", 16, 16],
        ],
        automation: [],
      })),
    );
    expect(bridgeJson("list_versions")).toEqual({ versions: [] });

    const baseline = JSON.parse(readFileSync(baselineFile, "utf8")) as Baseline;
    exportPath = join(setupDir, "exports", "after.mp3");
    expect(baseline).toEqual({
      scenario: "m4-versions",
      exportPath,
      chorus: { start: 16, end: 32 },
      riseRange: { start: 24, end: 32 },
    });
    expect(statSync(join(setupDir, "exports")).isDirectory()).toBe(true);
    expect(existsSync(exportPath)).toBe(false);
  });

  it("T-088 AC2 check.mjs m4-versions fails every rule on the prepared project", () => {
    const result = check();
    expect(result.status, result.stderr).toBe(1);
    expect(result.stdout).toContain(`${line(false, CHECKS.versions)}  -- no version 'before', no version 'after'`);
    expect(result.stdout).toContain(line(false, CHECKS.rise));
    expect(result.stdout).toContain(line(false, CHECKS.diff));
    expect(result.stdout).toContain(`${line(false, CHECKS.mp3)}  -- no file at ${exportPath}`);
    expect(result.stdout).toContain("Result: FAIL");
  });

  it("T-088 AC2 fails without the 'after' version even with the rise and a 320 kbps MP3", () => {
    const track = chords();
    bridgeJson("save_version", { name: "before" });
    rise(track.id, -6, 0);
    exportMp3(320);
    const result = check();
    expect(result.status).toBe(1);
    expect(result.stdout).toContain(`${line(false, CHECKS.versions)}  -- no version 'after' (versions: v1 "before")`);
    expect(result.stdout).toContain(`${line(false, CHECKS.rise)}  -- no version 'after'`);
    expect(result.stdout).toContain(line(false, CHECKS.diff));
    expect(result.stdout).toContain(`${line(true, CHECKS.mp3)}  -- ${exportPath}: MPEG-1 Layer III, 320 kbps`);
  });

  it("T-088 AC1 the requested steps through MCP tools pass every rule", () => {
    bridgeJson("save_version", { name: "after" });
    const diff = bridgeJson("diff_versions", { from: "v1", to: "v2" }) as { summary: string };
    expect(diff.summary).toContain("automation");
    exportMp3(320);
    const result = check();
    expect(result.stdout).toContain(`${line(true, CHECKS.versions)}  -- before = v1, after = v2`);
    expect(result.stdout).toContain(`${line(true, CHECKS.rise)}  -- Chords volume -6 -> 0 dB (+6 dB)`);
    expect(result.stdout).toContain(
      `${line(true, CHECKS.diff)}  -- Automation of volume on track "Chords" added (2 points)`,
    );
    expect(result.stdout).toMatch(
      new RegExp(`PASS {2}${CHECKS.mp3.replace(/[()]/g, "\\$&")} {2}-- .*320 kbps, 48000 Hz, joint stereo`),
    );
    expect(result.stdout).toContain("Result: PASS");
    expect(result.status).toBe(0);
  });

  it("T-088 AC1 a 192 kbps MP3 at the requested path fails the MP3 rule", () => {
    exportMp3(192);
    const result = check();
    expect(result.status).toBe(1);
    expect(result.stdout).toMatch(/FAIL {2}an MP3 at 320 kbps .*: bit rate 192 kbps, not 320 CBR\n/);
    exportMp3(320);
    expect(check().status).toBe(0);
  });

  it("T-088 AC1 automation changed after saving 'after' fails the rise rule; undo restores it", () => {
    rise(chords().id, 0, -6);
    const changed = check();
    expect(changed.status).toBe(1);
    expect(changed.stdout).toContain(
      `${line(false, CHECKS.rise)}  -- the open project's automation differs from 'after'`,
    );
    bridgeJson("undo_edit");
    expect(check().status).toBe(0);
  });

  it("T-088 AC1 the project switched to 'before' fails the rise rule; switching back to 'after' passes", () => {
    bridgeJson("switch_version", { id: "v1" });
    const onBefore = check();
    expect(onBefore.status).toBe(1);
    expect(onBefore.stdout).toContain(
      `${line(false, CHECKS.rise)}  -- the open project's automation differs from 'after'`,
    );
    expect(onBefore.stdout).toContain(line(true, CHECKS.diff));
    bridgeJson("switch_version", { id: "v2" });
    expect(check().status).toBe(0);
  });
});

describe("T-088 run-scenario.sh m4-versions end-to-end with a fake claude CLI", () => {
  const fakeClaude = join(mcpServerDir, "test", "fixtures", "fake-claude.mjs");

  async function runScenario(mode: "full" | "no-after"): Promise<{ result: Run; out: string }> {
    const out = mkdtempSync(join(tmpdir(), "vibe-t088-run-"));
    const result = run("bash", [join(aiDir, "run-scenario.sh"), "m4-versions"], {
      CLAUDE_BIN: fakeClaude,
      FAKE_CLAUDE_M4: mode,
      VIBE_AI_OUT: out,
    });
    const pid = Number(/\(pid (\d+)\)/.exec(result.stdout)?.[1]);
    expect(pid, result.stdout + result.stderr).toBeGreaterThan(0);
    await waitForExit(pid, 20_000);
    return { result, out };
  }

  it("T-088 AC1 the harness fills in the export path, the agent does the steps and the checker passes", async () => {
    const { result, out } = await runScenario("full");
    try {
      expect(result.status, result.stdout + result.stderr).toBe(0);
      const exportPath = join(out, "setup", "exports", "after.mp3");
      expect(readFileSync(join(out, "prompt.txt"), "utf8")).toContain(`\n${exportPath}\n`);
      expect(existsSync(exportPath)).toBe(true);
      const checkText = readFileSync(join(out, "check.txt"), "utf8");
      for (const name of Object.values(CHECKS)) expect(checkText).toContain(line(true, name));
      expect(checkText).toContain("(the agent compared: diff_versions x1, toggle_ab_version x0)");
      expect(checkText).toContain("Result: PASS");
      const state = JSON.parse(readFileSync(join(out, "state.json"), "utf8")) as {
        toolCalls: { tool: string }[];
        versions: { versions: { name: string }[] };
        mp3: { path: string; bitratesKbps: number[] };
      };
      expect(state.toolCalls.map((c) => c.tool)).toEqual([
        "get_project",
        "save_version",
        "set_points_automation",
        "save_version",
        "diff_versions",
        "export_audio",
      ]);
      expect(state.versions.versions.map((v) => v.name)).toEqual(["before", "after"]);
      expect(state.mp3).toMatchObject({ path: exportPath, bitratesKbps: [320] });
    } finally {
      rmSync(out, { recursive: true, force: true });
    }
  });

  it("T-088 AC2 an agent that never saves 'after' fails the run (exit 1)", async () => {
    const { result, out } = await runScenario("no-after");
    try {
      expect(result.status, result.stdout + result.stderr).toBe(1);
      expect(result.stdout).toContain(`${line(false, CHECKS.versions)}  -- no version 'after'`);
      expect(result.stdout).toContain(line(true, CHECKS.mp3));
    } finally {
      rmSync(out, { recursive: true, force: true });
    }
  });
});
