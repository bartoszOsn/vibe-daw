// T-037: integration tests of the real-AI scenario harness in tests/ai against a real headless engine:
// engine.sh (start/stop), the shell bridge mcp-call.mjs, the standalone checker check.mjs and
// run-scenario.sh end-to-end with a fake `claude` CLI (test/fixtures/fake-claude.mjs), so no AI
// subscription is needed. The real AI run (claude -p) is manual, see tests/ai/README.md.
import { spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { isAbsolute, join, relative } from "node:path";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { engineBinary, isAlive, mcpServerDir, repoRoot, waitForExit } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");

interface Run {
  status: number | null;
  stdout: string;
  stderr: string;
}

function run(command: string, args: string[], env: Record<string, string> = {}, input?: string): Run {
  const result = spawnSync(command, args, {
    cwd: repoRoot,
    encoding: "utf8",
    env: { ...process.env, VIBE_ENGINE_BIN: engineBinary(), ...env },
    timeout: 120_000,
    maxBuffer: 16 * 1024 * 1024, // the tool list with all schemas is over the default of 1 MiB
    ...(input === undefined ? {} : { input }),
  });
  if (result.error) throw result.error;
  return { status: result.status, stdout: result.stdout, stderr: result.stderr };
}

describe("T-037 bridge and checker against a running engine", () => {
  let workDir = "";
  let engineDir = "";
  let url = "";
  let pid = 0;

  const bridge = (...args: string[]): Run =>
    run(process.execPath, [join(aiDir, "mcp-call.mjs"), ...args], { VIBE_ENGINE_URL: url });
  const bridgeJson = (tool: string, args: unknown): unknown => {
    const result = bridge(tool, JSON.stringify(args));
    expect(result.status, `${tool}: ${result.stdout}${result.stderr}`).toBe(0);
    return JSON.parse(result.stdout);
  };
  const check = (): Run => run(process.execPath, [join(aiDir, "check.mjs"), "m1-loop", "--engine-url", url]);

  beforeAll(() => {
    workDir = mkdtempSync(join(tmpdir(), "vibe-t037-"));
    engineDir = join(workDir, "engine");
    const started = run("bash", [join(aiDir, "engine.sh"), "start", engineDir]);
    expect(started.status, started.stderr).toBe(0);
    url = started.stdout.trim();
    pid = Number(readFileSync(join(engineDir, "engine.pid"), "utf8"));
  });

  afterAll(() => {
    if (engineDir) run("bash", [join(aiDir, "engine.sh"), "stop", engineDir]);
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-037 engine.sh start prints the URL of an engine listening on a free port", () => {
    expect(url).toMatch(/^ws:\/\/127\.0\.0\.1:\d+$/);
    expect(url).not.toBe("ws://127.0.0.1:7653");
    expect(isAlive(pid)).toBe(true);
  });

  it("T-037 mcp-call.mjs --list / --describe show the MCP tools", () => {
    const list = bridge("--list");
    expect(list.status, list.stderr).toBe(0);
    expect(list.stdout).toMatch(/^create_track {2}\S/m);
    expect(list.stdout).toMatch(/^add_notes {2}\S/m);

    const json = bridge("--list", "--json");
    const tools = JSON.parse(json.stdout) as { name: string; inputSchema: { type: string } }[];
    expect(tools.find((tool) => tool.name === "get_project")?.inputSchema.type).toBe("object");

    const described = bridge("--describe", "create_midi_clip");
    expect(described.status).toBe(0);
    expect((JSON.parse(described.stdout) as { name: string }).name).toBe("create_midi_clip");
  });

  it("T-037 mcp-call.mjs reports tool errors with exit 1 and usage errors with exit 2", () => {
    const toolError = bridge("rename_track", JSON.stringify({ trackId: "no-such-track", name: "x" }));
    expect(toolError.status).toBe(1);
    expect((JSON.parse(toolError.stdout) as { error: { code: string } }).error.code).toBe("track_not_found");

    expect(bridge("no_such_tool", "{}").status).toBe(2);
    expect(bridge("get_project", "{not json").status).toBe(2);
    expect(bridge().status).toBe(2);
  });

  it("T-037 AC1 check.mjs fails on the empty project and passes after the loop is built through the bridge", () => {
    bridgeJson("new_project", {});
    const empty = check();
    expect(empty.status, empty.stderr).toBe(1);
    expect(empty.stdout).toContain("FAIL  tempo is 100 BPM  -- tempoBpm = 120");

    bridgeJson("set_tempo_transport", { tempoBpm: 100 });
    const parts: [string, number[][]][] = [
      [
        "Chords",
        [
          [60, 64, 67],
          [57, 60, 64],
          [53, 57, 60],
          [55, 59, 62],
        ],
      ],
      [
        "Bass",
        [
          [36, 43],
          [33, 40],
          [29, 36],
          [31, 38],
        ],
      ],
    ];
    for (const [name, bars] of parts) {
      const { track } = bridgeJson("create_track", { kind: "midi", name }) as { track: { id: string } };
      bridgeJson("add_instrument_device", { trackId: track.id });
      const { clip } = bridgeJson("create_midi_clip", {
        trackId: track.id,
        start: 0,
        length: 16,
      }) as { clip: { id: string } };
      // JSON args from stdin ("-") work too.
      const added = run(
        process.execPath,
        [join(aiDir, "mcp-call.mjs"), "add_notes", "-"],
        { VIBE_ENGINE_URL: url },
        JSON.stringify({
          clipId: clip.id,
          notes: bars.flatMap((pitches, bar) => pitches.map((pitch) => ({ pitch, start: bar * 4, length: 4 }))),
        }),
      );
      expect(added.status, added.stdout + added.stderr).toBe(0);
    }
    const passed = check();
    expect(passed.stdout).toContain("Result: PASS");
    expect(passed.status).toBe(0);

    // The checker reads through a read-only MCP connection and changes nothing.
    const before = bridgeJson("get_project", {});
    check();
    expect(bridgeJson("get_project", {})).toEqual(before);

    bridgeJson("set_tempo_transport", { tempoBpm: 120 });
    const wrongTempo = check();
    expect(wrongTempo.status).toBe(1);
    expect(wrongTempo.stdout).toContain("FAIL  tempo is 100 BPM");
  });

  it("T-037 engine.sh stop stops only that engine", async () => {
    const stopped = run("bash", [join(aiDir, "engine.sh"), "stop", engineDir]);
    expect(stopped.status).toBe(0);
    await waitForExit(pid, 20_000);
    expect(existsSync(join(engineDir, "engine.pid"))).toBe(false);
  });
});

describe("T-037 run-scenario.sh end-to-end with a fake claude CLI", () => {
  const fakeClaude = join(mcpServerDir, "test", "fixtures", "fake-claude.mjs");

  /** Runs the harness; `explicitOut` false = its default output folder (a new temp folder outside the repo). */
  async function runScenario(
    tempo: number,
    explicitOut = true,
  ): Promise<{ result: Run; out: string; cleanup: () => void }> {
    const env: Record<string, string> = { CLAUDE_BIN: fakeClaude, FAKE_CLAUDE_TEMPO: String(tempo) };
    if (explicitOut) env.VIBE_AI_OUT = mkdtempSync(join(tmpdir(), "vibe-t037-run-"));
    const result = run("bash", [join(aiDir, "run-scenario.sh"), "m1-loop"], env);
    const out = env.VIBE_AI_OUT ?? /^\[run-scenario\] output: (.+)$/m.exec(result.stdout)?.[1] ?? "";
    expect(out, result.stdout + result.stderr).not.toBe("");
    // The engine started by the harness is stopped when it exits.
    const pid = Number(/\(pid (\d+)\)/.exec(result.stdout)?.[1]);
    expect(pid, result.stdout + result.stderr).toBeGreaterThan(0);
    await waitForExit(pid, 20_000);
    return {
      result,
      out,
      cleanup: () => {
        rmSync(out, { recursive: true, force: true });
      },
    };
  }

  it("T-037 AC1 a run that builds the right loop passes and leaves transcript, config, state and checker output", async () => {
    const { result, out, cleanup } = await runScenario(100, false);
    try {
      expect(result.status, result.stdout + result.stderr).toBe(0);
      // Default output folder (and the agent's working directory, checked by fake-claude) is outside the repo,
      // so the agent does not load this repository's CLAUDE.md or project settings.
      expect(relative(repoRoot, out).startsWith("..") || isAbsolute(relative(repoRoot, out)), out).toBe(true);
      expect(result.stdout).toContain("Result: PASS");
      expect(readFileSync(join(out, "transcript.jsonl"), "utf8")).toContain('"type":"result"');
      expect(readFileSync(join(out, "answer.txt"), "utf8")).toContain("Created Chords and Bass.");
      expect(readFileSync(join(out, "check.txt"), "utf8")).toContain("Result: PASS");
      expect(readFileSync(join(out, "prompt.txt"), "utf8")).toContain("C–Am–F–G");
      const config = JSON.parse(readFileSync(join(out, "mcp-config.json"), "utf8")) as {
        mcpServers: Record<string, { env: { VIBE_ENGINE_URL: string } }>;
      };
      expect(Object.keys(config.mcpServers)).toEqual(["vibe-daw"]);
      expect(config.mcpServers["vibe-daw"]?.env.VIBE_ENGINE_URL).toMatch(/^ws:\/\/127\.0\.0\.1:\d+$/);
      const state = JSON.parse(readFileSync(join(out, "state.json"), "utf8")) as { project: { tempoBpm: number } };
      expect(state.project.tempoBpm).toBe(100);
    } finally {
      cleanup();
    }
  });

  it("T-037 AC2 a run that sets the wrong tempo exits 1 with the failing check", async () => {
    const { result, cleanup } = await runScenario(120);
    try {
      expect(result.status, result.stdout + result.stderr).toBe(1);
      expect(result.stdout).toContain("FAIL  tempo is 100 BPM  -- tempoBpm = 120");
    } finally {
      cleanup();
    }
  });
});
