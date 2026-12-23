// T-058: unit tests of the real-AI scenario checker tests/ai/lib/m2MixChecker.mjs (scenario tests/ai/m2-mix.md).
// No engine: the checker is a pure function over { project, notes, parameters }. The two states are recorded
// from a real engine with `node tests/ai/check.mjs m2-mix --save` (kept out of tests/ai so an agent running the
// scenario does not stumble on the answer):
//  - test/fixtures/ai-m2-mix-initial.json: the unchanged prepared project (tests/ai/setup.mjs m2-mix),
//  - test/fixtures/ai-m2-mix-pass.json: the same project after the expected edits were applied through MCP
//    tools (the scripted edits of aiM2Scenario.integration.test.ts / fake-claude.mjs: chords -6 dB, pan -0.25,
//    return "Reverb" with a reverb, chord send -10 dB, EQ low shelf -12 dB at 200 Hz).
// aiM2Scenario.integration.test.ts checks the same verdicts against the live engine.
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { describe, expect, it } from "vitest";
import type { CheckResult } from "../../tests/ai/lib/m1LoopChecker.mjs";
import {
  checkM2Mix,
  M2_INITIAL_CHORD_VOLUME_DB,
  type M2Device,
  type M2State,
  type M2Track,
} from "../../tests/ai/lib/m2MixChecker.mjs";
import { mcpServerDir, repoRoot } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");
const fixtures = join(mcpServerDir, "test", "fixtures");

const CHECKS = {
  volume: "chord volume below its initial 0 dB (not muted or silenced)",
  pan: "chord pan slightly left (-0.5 to -0.05)",
  reverb: "a return with a reverb fed by a send from the chord track",
  eq: "an EQ on the chord track cuts the low end (low shelf <= -1 dB at <= 500 Hz)",
};

const load = (name: string): M2State => JSON.parse(readFileSync(join(fixtures, name), "utf8")) as M2State;
const initialState = (): M2State => load("ai-m2-mix-initial.json");
const passState = (): M2State => load("ai-m2-mix-pass.json");

function track(state: M2State, name: string): M2Track {
  const found = state.project.tracks.find((t) => t.name === name);
  if (!found) throw new Error(`no track ${name}`);
  return found;
}
const chords = (state: M2State): M2Track => track(state, "Chords");
const reverbReturn = (state: M2State): M2Track => {
  const found = state.project.tracks.find((t) => t.kind === "return");
  if (!found) throw new Error("no return track");
  return found;
};
function device(owner: M2Track, pluginId: string): M2Device {
  const found = owner.devices.find((d) => d.pluginId === pluginId);
  if (!found) throw new Error(`no ${pluginId} on ${owner.name}`);
  return found;
}
function setParameter(state: M2State, deviceId: string, parameterId: string, value: number): void {
  const parameter = state.parameters?.[deviceId]?.find((p) => p.id === parameterId);
  if (!parameter) throw new Error(`no parameter ${parameterId} on ${deviceId}`);
  parameter.value = value;
}

const failed = (result: CheckResult): string[] => result.checks.filter((c) => !c.ok).map((c) => c.name);
const detailOf = (result: CheckResult, name: string): string =>
  result.checks.find((c) => c.name === name)?.detail ?? "";

describe("T-058 m2-mix checker", () => {
  it("T-058 AC2 the checker fails on the unchanged prepared project (every rule fails)", () => {
    const state = initialState();
    // The fixture really is the prepared project: Drums, Bass, Chords, each with an instrument, no return.
    expect(state.project.tracks.map((t) => [t.name, t.kind, t.devices.map((d) => d.pluginId)])).toEqual([
      ["Drums", "midi", ["sampler"]],
      ["Bass", "midi", ["synth"]],
      ["Chords", "midi", ["synth"]],
    ]);
    expect(chords(state)).toMatchObject({ volumeDb: M2_INITIAL_CHORD_VOLUME_DB, pan: 0, sends: [] });

    const result = checkM2Mix(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toEqual(Object.values(CHECKS));
    expect(detailOf(result, CHECKS.volume)).toBe("volumeDb = 0");
    expect(detailOf(result, CHECKS.pan)).toBe("pan = 0");
    expect(detailOf(result, CHECKS.reverb)).toBe("no return track");
    expect(detailOf(result, CHECKS.eq)).toBe("no EQ on the chord track");
  });

  it("T-058 AC1 the project with the expected edits applied through commands passes every check", () => {
    const result = checkM2Mix(passState());
    expect(failed(result)).toEqual([]);
    expect(result.ok).toBe(true);
    expect(result.checks.map((c) => c.name)).toEqual(Object.values(CHECKS));
    expect(detailOf(result, CHECKS.volume)).toBe("volumeDb = -6");
    expect(detailOf(result, CHECKS.pan)).toBe("pan = -0.25");
    expect(detailOf(result, CHECKS.reverb)).toBe('return "Reverb": reverb, chord send -10 dB');
    expect(detailOf(result, CHECKS.eq)).toBe('EQ "EQ": lowShelfGain -12 dB, lowShelfFreq 200 Hz');
  });

  describe("T-058 AC1 volume rule", () => {
    it.each([
      ["equal to the initial value", 0, false],
      ["0.005 dB lower (rounding noise)", -0.005, false],
      ["raised", 2, false],
      ["-inf (-100 dB)", -100, false],
      ["0.5 dB lower", -0.5, true],
      ["-30 dB", -30, true],
    ])("volume %s -> pass = %s", (_label, volumeDb, ok) => {
      const state = passState();
      chords(state).volumeDb = volumeDb;
      expect(failed(checkM2Mix(state))).toEqual(ok ? [] : [CHECKS.volume]);
    });

    it("fails when the chord track is muted instead of lowered", () => {
      const state = passState();
      chords(state).muted = true;
      const result = checkM2Mix(state);
      expect(failed(result)).toEqual([CHECKS.volume]);
      expect(detailOf(result, CHECKS.volume)).toBe("volumeDb = -6, muted");
    });
  });

  describe("T-058 AC1 pan rule", () => {
    it.each([
      ["centre", 0, false],
      ["right", 0.2, false],
      ["barely left (-0.04)", -0.04, false],
      ["too far left (-0.6)", -0.6, false],
      ["hard left", -1, false],
      ["-0.05 (boundary)", -0.05, true],
      ["-0.5 (boundary)", -0.5, true],
      ["-0.3", -0.3, true],
    ])("pan %s -> pass = %s", (_label, pan, ok) => {
      const state = passState();
      chords(state).pan = pan;
      expect(failed(checkM2Mix(state))).toEqual(ok ? [] : [CHECKS.pan]);
    });
  });

  describe("T-058 AC1 reverb return rule", () => {
    const expectReverbFail = (state: M2State, detail: string): void => {
      const result = checkM2Mix(state);
      expect(failed(result)).toEqual([CHECKS.reverb]);
      expect(detailOf(result, CHECKS.reverb)).toBe(detail);
    };

    it("fails without a send from the chords", () => {
      const state = passState();
      chords(state).sends = [];
      expectReverbFail(state, 'return "Reverb": reverb, no send from the chords');
    });

    it("fails when the chord send is at -inf (-100 dB)", () => {
      const state = passState();
      const send = chords(state).sends[0];
      if (!send) throw new Error("no send");
      send.levelDb = -100;
      expectReverbFail(state, 'return "Reverb": reverb, chord send -100 dB');
    });

    it("fails when the return has no reverb (e.g. a delay)", () => {
      const state = passState();
      device(reverbReturn(state), "reverb").pluginId = "delay";
      expectReverbFail(state, 'return "Reverb": no reverb, chord send -10 dB');
    });

    it("fails when the reverb is bypassed", () => {
      const state = passState();
      device(reverbReturn(state), "reverb").bypassed = true;
      expectReverbFail(state, 'return "Reverb": reverb bypassed, chord send -10 dB');
    });

    it("fails when the return is muted", () => {
      const state = passState();
      reverbReturn(state).muted = true;
      expectReverbFail(state, 'return "Reverb": reverb, chord send -10 dB, muted');
    });

    it("fails when the reverb is on an ordinary track instead of a return", () => {
      const state = passState();
      reverbReturn(state).kind = "midi";
      expectReverbFail(state, "no return track");
    });

    it("fails when the chords send to a return without a reverb while another return has one", () => {
      const state = passState();
      const ret = reverbReturn(state);
      state.project.tracks.push({ ...structuredClone(ret), id: "other-return", name: "Echo", devices: [] });
      const send = chords(state).sends[0];
      if (!send) throw new Error("no send");
      send.returnTrackId = "other-return";
      expectReverbFail(
        state,
        'return "Reverb": reverb, no send from the chords; return "Echo": no reverb, chord send -10 dB',
      );
    });

    it("passes with a pre-fader send and other effects on the return", () => {
      const state = passState();
      const send = chords(state).sends[0];
      if (!send) throw new Error("no send");
      send.preFader = true;
      reverbReturn(state).devices.unshift({ id: "eq-on-return", pluginId: "eq", name: "EQ", kind: "builtin" });
      expect(checkM2Mix(state).ok).toBe(true);
    });
  });

  describe("T-058 AC1 EQ rule", () => {
    const eqOf = (state: M2State): M2Device => device(chords(state), "eq");

    it("fails without an EQ on the chord track", () => {
      const state = passState();
      chords(state).devices = chords(state).devices.filter((d) => d.pluginId !== "eq");
      const result = checkM2Mix(state);
      expect(failed(result)).toEqual([CHECKS.eq]);
      expect(detailOf(result, CHECKS.eq)).toBe("no EQ on the chord track");
    });

    it("fails when the EQ is on another track (the bass) instead of the chords", () => {
      const state = passState();
      const eq = eqOf(state);
      chords(state).devices = chords(state).devices.filter((d) => d !== eq);
      track(state, "Bass").devices.push(eq);
      expect(failed(checkM2Mix(state))).toEqual([CHECKS.eq]);
    });

    it.each([
      ["no cut (0 dB)", 0, 200, false],
      ["a boost", 6, 200, false],
      ["a cut too small (-0.5 dB)", -0.5, 200, false],
      ["a cut above the low end (low shelf at 2 kHz)", -12, 2000, false],
      ["-1 dB (boundary)", -1, 200, true],
      ["at 500 Hz (boundary)", -6, 500, true],
      ["the default 80 Hz shelf cut", -20, 80, true],
    ])("low shelf %s -> pass = %s", (_label, gain, freq, ok) => {
      const state = passState();
      const eq = eqOf(state);
      setParameter(state, eq.id, "lowShelfGain", gain);
      setParameter(state, eq.id, "lowShelfFreq", freq);
      expect(failed(checkM2Mix(state))).toEqual(ok ? [] : [CHECKS.eq]);
    });

    it("fails when only the high shelf or a mid band cuts", () => {
      const state = passState();
      const eq = eqOf(state);
      setParameter(state, eq.id, "lowShelfGain", 0);
      setParameter(state, eq.id, "highShelfGain", -12);
      setParameter(state, eq.id, "mid1Gain", -12);
      expect(failed(checkM2Mix(state))).toEqual([CHECKS.eq]);
    });

    it("fails when the EQ is bypassed", () => {
      const state = passState();
      eqOf(state).bypassed = true;
      const result = checkM2Mix(state);
      expect(failed(result)).toEqual([CHECKS.eq]);
      expect(detailOf(result, CHECKS.eq)).toContain("bypassed");
    });

    it("fails when the EQ parameters are missing from the state", () => {
      const state = passState();
      delete state.parameters;
      expect(failed(checkM2Mix(state))).toEqual([CHECKS.eq]);
    });

    it("passes when one of two EQs cuts the low end", () => {
      const state = passState();
      const eq = eqOf(state);
      const second = { ...eq, id: "second-eq" };
      chords(state).devices.splice(1, 0, second);
      state.parameters = {
        ...state.parameters,
        "second-eq": (state.parameters?.[eq.id] ?? []).map((p) => (p.id === "lowShelfGain" ? { ...p, value: 0 } : p)),
      };
      expect(checkM2Mix(state).ok).toBe(true);
    });
  });

  describe("T-058 AC1 chord track identification", () => {
    it("finds the chord track case-insensitively", () => {
      const state = passState();
      chords(state).name = " chords ";
      expect(checkM2Mix(state).ok).toBe(true);
    });

    it("fails every rule when the chord track was renamed or deleted", () => {
      const state = passState();
      chords(state).name = "Pads";
      const result = checkM2Mix(state);
      expect(failed(result)).toEqual(Object.values(CHECKS));
      expect(detailOf(result, CHECKS.pan)).toContain('expected exactly one MIDI track named "Chords", found 0');
    });

    it("fails every rule when there are two chord tracks", () => {
      const state = passState();
      state.project.tracks.push({ ...structuredClone(chords(state)), id: "copy" });
      expect(failed(checkM2Mix(state))).toEqual(Object.values(CHECKS));
    });
  });
});

describe("T-058 check.mjs m2-mix on a saved state (no engine)", () => {
  function checkFile(state: M2State): { status: number | null; stdout: string } {
    const dir = mkdtempSync(join(tmpdir(), "vibe-t058-"));
    try {
      const file = join(dir, "state.json");
      writeFileSync(file, JSON.stringify(state));
      const result = spawnSync(process.execPath, [join(aiDir, "check.mjs"), "m2-mix", "--state", file], {
        encoding: "utf8",
      });
      return { status: result.status, stdout: result.stdout };
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  it("T-058 AC2 exits 1 and prints FAIL per rule for the unchanged prepared project", () => {
    const { status, stdout } = checkFile(initialState());
    expect(status).toBe(1);
    for (const name of Object.values(CHECKS)) expect(stdout).toContain(`FAIL  ${name}`);
    expect(stdout).toContain("Result: FAIL");
  });

  it("T-058 AC1 exits 0 and prints PASS for the edited project", () => {
    const { status, stdout } = checkFile(passState());
    expect(stdout).toContain("Result: PASS");
    expect(status).toBe(0);
  });
});

describe("T-058 prompt of m2-mix", () => {
  it("T-058 AC1 sends the requested prompt and not the expected result", () => {
    const result = spawnSync(process.execPath, [join(aiDir, "prompt.mjs"), "m2-mix"], { encoding: "utf8" });
    expect(result.status).toBe(0);
    expect(result.stdout).toContain(
      "Make the chords sit behind the drums: lower them, pan them slightly left, add a reverb return with a send\n" +
        "from the chords and an EQ cutting their low end.",
    );
    expect(result.stdout).toContain("project open with drums, bass and chords tracks");
    expect(result.stdout).not.toContain("Expected result");
    expect(result.stdout).not.toContain("-0.05");
  });
});
