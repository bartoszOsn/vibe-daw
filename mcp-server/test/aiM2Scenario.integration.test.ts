// T-058: integration tests of the real-AI scenario m2-mix against a real headless engine, without an AI:
//  - tests/ai/setup.mjs builds the prepared project (drums, bass, chords) only through MCP tools,
//  - tests/ai/check.mjs m2-mix fails on that unchanged project (AC2) and passes after the expected edits were
//    applied through MCP tools via the shell bridge (scripted, no AI),
//  - run-scenario.sh m2-mix end-to-end with the fake claude CLI (setup -> "agent" -> checker).
// The real AI run (claude -p) is manual, see tests/ai/README.md.
import { spawnSync } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { engineBinary, mcpServerDir, repoRoot, waitForExit } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");

const CHECKS = [
  "chord volume below its initial 0 dB (not muted or silenced)",
  "chord pan slightly left (-0.5 to -0.05)",
  "a return with a reverb fed by a send from the chord track",
  "an EQ on the chord track cuts the low end (low shelf <= -1 dB at <= 500 Hz)",
];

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
    timeout: 120_000,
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
  sends: { returnTrackId: string; levelDb: number }[];
}
interface Project {
  tempoBpm: number;
  path?: string;
  loop: { enabled: boolean; start: number; length: number };
  tracks: Track[];
}

describe("T-058 prepared project and checker against a running engine", () => {
  let workDir = "";
  let engineDir = "";
  let url = "";

  const bridgeJson = (tool: string, args: unknown = {}): unknown => {
    const result = run(process.execPath, [join(aiDir, "mcp-call.mjs"), tool, JSON.stringify(args)], {
      VIBE_ENGINE_URL: url,
    });
    expect(result.status, `${tool}: ${result.stdout}${result.stderr}`).toBe(0);
    return JSON.parse(result.stdout);
  };
  const check = (): Run => run(process.execPath, [join(aiDir, "check.mjs"), "m2-mix", "--engine-url", url]);
  const chords = (project: Project): Track => {
    const found = project.tracks.find((t) => t.name === "Chords");
    if (!found) throw new Error("no Chords track");
    return found;
  };

  beforeAll(() => {
    workDir = mkdtempSync(join(tmpdir(), "vibe-t058-"));
    engineDir = join(workDir, "engine");
    const started = run("bash", [join(aiDir, "engine.sh"), "start", engineDir]);
    expect(started.status, started.stderr).toBe(0);
    url = started.stdout.trim();
  });

  afterAll(() => {
    if (engineDir) run("bash", [join(aiDir, "engine.sh"), "stop", engineDir]);
    if (workDir) rmSync(workDir, { recursive: true, force: true });
  });

  it("T-058 AC1 setup.mjs builds the prepared project (drums, bass, chords) through MCP tools and saves it", () => {
    const setupDir = join(workDir, "setup");
    const setup = run(process.execPath, [join(aiDir, "setup.mjs"), "m2-mix", "--engine-url", url, "--dir", setupDir]);
    expect(setup.status, setup.stdout + setup.stderr).toBe(0);
    expect(setup.stdout).toContain("[setup] m2-mix: prepared project ready");

    const project = bridgeJson("get_project") as Project;
    expect(project.tempoBpm).toBe(96);
    expect(project.loop).toEqual({ enabled: true, start: 0, length: 16 });
    expect(project.path).toBe(join(setupDir, "m2-mix.vibe"));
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
      { name: "Drums", kind: "midi", volumeDb: 0, pan: 0, devices: ["sampler"], clips: [["midi", 16]], sends: [] },
      { name: "Bass", kind: "midi", volumeDb: -3, pan: 0, devices: ["synth"], clips: [["midi", 16]], sends: [] },
      { name: "Chords", kind: "midi", volumeDb: 0, pan: 0, devices: ["synth"], clips: [["midi", 16]], sends: [] },
    ]);
    // Every track plays notes; the drum sampler has its three generated samples.
    for (const track of project.tracks) {
      const clip = track.clips[0];
      if (!clip) throw new Error(`no clip on ${track.name}`);
      expect((bridgeJson("list_notes", { clipId: clip.id }) as { notes: unknown[] }).notes.length).toBeGreaterThan(0);
    }
    const sampler = project.tracks[0]?.devices[0]?.id;
    const sounds = bridgeJson("get_sounds_sampler", { deviceId: sampler }) as { sounds: { name: string }[] };
    expect(sounds.sounds).toHaveLength(3);
    // The project renders audibly (the drums, bass and chords make sound).
    const render = bridgeJson("render_project", { path: join(workDir, "prepared.wav") }) as { peakDb: number };
    expect(render.peakDb).toBeGreaterThan(-20);
  });

  it("T-058 AC2 check.mjs m2-mix fails every rule on the unchanged prepared project", () => {
    const result = check();
    expect(result.status, result.stderr).toBe(1);
    for (const name of CHECKS) expect(result.stdout).toContain(`FAIL  ${name}`);
    expect(result.stdout).toContain("Result: FAIL");
  });

  it("T-058 AC1 check.mjs m2-mix passes after the expected edits were applied through MCP tools", () => {
    const before = bridgeJson("get_project") as Project;
    const chordId = chords(before).id;
    bridgeJson("set_volume_mixer", { trackId: chordId, volumeDb: -6 });
    expect(check().stdout).toContain(`PASS  ${CHECKS[0]}`);
    bridgeJson("set_pan_mixer", { trackId: chordId, pan: -0.25 });
    expect(check().stdout).toContain(`PASS  ${CHECKS[1]}`);
    const { track: reverbReturn } = bridgeJson("create_track", { kind: "return", name: "Reverb" }) as { track: Track };
    bridgeJson("add_effect_device", { trackId: reverbReturn.id, pluginId: "reverb" });
    bridgeJson("add_send", { trackId: chordId, returnTrackId: reverbReturn.id, levelDb: -10 });
    expect(check().stdout).toContain(`PASS  ${CHECKS[2]}`);
    const { device: eq } = bridgeJson("add_effect_device", {
      trackId: chordId,
      pluginId: "eq",
    }) as { device: { id: string } };
    // An EQ that does not cut the low end yet (default flat) is not enough.
    const flat = check();
    expect(flat.status).toBe(1);
    expect(flat.stdout).toContain(`FAIL  ${CHECKS[3]}  -- EQ "EQ": lowShelfGain 0 dB, lowShelfFreq 80 Hz`);
    bridgeJson("set_parameter_device", { deviceId: eq.id, parameterId: "lowShelfFreq", value: 200 });
    bridgeJson("set_parameter_device", { deviceId: eq.id, parameterId: "lowShelfGain", value: -12 });

    const passed = check();
    expect(passed.stdout).toContain("Result: PASS");
    expect(passed.status).toBe(0);

    // The checker reads through a read-only MCP connection and changes nothing.
    const after = bridgeJson("get_project") as Project;
    check();
    expect(bridgeJson("get_project") as Project).toEqual(after);

    // Undoing the last edit (the low-shelf gain) makes the EQ rule fail again.
    bridgeJson("undo_edit");
    const undone = check();
    expect(undone.status).toBe(1);
    expect(undone.stdout).toContain(`FAIL  ${CHECKS[3]}`);
  });
});

describe("T-058 run-scenario.sh m2-mix end-to-end with a fake claude CLI", () => {
  const fakeClaude = join(mcpServerDir, "test", "fixtures", "fake-claude.mjs");

  async function runScenario(edits: "apply" | "none"): Promise<{ result: Run; out: string }> {
    const out = mkdtempSync(join(tmpdir(), "vibe-t058-run-"));
    const result = run("bash", [join(aiDir, "run-scenario.sh"), "m2-mix"], {
      CLAUDE_BIN: fakeClaude,
      FAKE_CLAUDE_M2: edits,
      VIBE_AI_OUT: out,
    });
    const pid = Number(/\(pid (\d+)\)/.exec(result.stdout)?.[1]);
    expect(pid, result.stdout + result.stderr).toBeGreaterThan(0);
    await waitForExit(pid, 20_000);
    return { result, out };
  }

  it("T-058 AC1 the harness prepares the project, runs the agent and the checker passes on the edited mix", async () => {
    const { result, out } = await runScenario("apply");
    try {
      expect(result.status, result.stdout + result.stderr).toBe(0);
      expect(readFileSync(join(out, "setup.txt"), "utf8")).toContain("prepared project ready");
      expect(existsSync(join(out, "setup", "m2-mix.vibe"))).toBe(true);
      expect(readFileSync(join(out, "prompt.txt"), "utf8")).toContain("Make the chords sit behind the drums");
      expect(readFileSync(join(out, "answer.txt"), "utf8")).toContain("Mixed the chords.");
      expect(readFileSync(join(out, "check.txt"), "utf8")).toContain("Result: PASS");
      const state = JSON.parse(readFileSync(join(out, "state.json"), "utf8")) as {
        project: Project;
        parameters: Record<string, unknown[]>;
      };
      expect(state.project.tracks.map((t) => t.name)).toEqual(["Drums", "Bass", "Chords", "Reverb"]);
      // The saved state includes the device parameters the EQ rule reads.
      for (const track of state.project.tracks)
        for (const device of track.devices) expect(state.parameters[device.id]).toBeDefined();
    } finally {
      rmSync(out, { recursive: true, force: true });
    }
  });

  it("T-058 AC2 an agent that changes nothing leaves the prepared project and the run exits 1", async () => {
    const { result, out } = await runScenario("none");
    try {
      expect(result.status, result.stdout + result.stderr).toBe(1);
      for (const name of CHECKS) expect(result.stdout).toContain(`FAIL  ${name}`);
    } finally {
      rmSync(out, { recursive: true, force: true });
    }
  });
});
