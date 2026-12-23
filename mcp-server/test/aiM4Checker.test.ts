// T-088: unit tests of the real-AI scenario checker tests/ai/lib/m4VersionsChecker.mjs (scenario
// tests/ai/m4-versions.md) and of the MP3 frame parser tests/ai/lib/mp3Header.mjs.
// No engine: the checker is a pure function over { project, versions, diffs, volumeLanes, mp3, baseline,
// toolCalls }. The two states were recorded from a real engine with `node tests/ai/check.mjs m4-versions
// --transcript <bridge log> --baseline <setup baseline> --save <file>` (kept out of tests/ai so an agent running
// the scenario does not find them):
//  - test/fixtures/ai-m4-versions-initial.json: the unchanged prepared project (tests/ai/setup.mjs m4-versions):
//    no versions, no automation, no MP3,
//  - test/fixtures/ai-m4-versions-pass.json: the same project after the requested steps through the bridge
//    (scripted, no AI): save_version "before", a Chords volume rise -6 -> 0 dB over beats 24-32, save_version
//    "after", diff_versions, export_audio 320 kbps MP3 to the baseline's export path.
// aiM4Scenario.integration.test.ts checks the same verdicts against the live engine.
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { describe, expect, it } from "vitest";
import type { CheckResult } from "../../tests/ai/lib/m1LoopChecker.mjs";
import {
  M4_CHECK_NAMES as CHECKS,
  checkM4Versions,
  laneRise,
  laneValueAt,
  type M4Diff,
  type M4Lane,
  type M4State,
} from "../../tests/ai/lib/m4VersionsChecker.mjs";
import { M4_VERSIONS_PROJECT, findVersion } from "../../tests/ai/lib/m4VersionsProject.mjs";
import { parseMp3, readFrameHeader } from "../../tests/ai/lib/mp3Header.mjs";
import { mcpServerDir, repoRoot } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");
const fixtures = join(mcpServerDir, "test", "fixtures");

const load = (name: string): M4State => JSON.parse(readFileSync(join(fixtures, name), "utf8")) as M4State;
const initialState = (): M4State => load("ai-m4-versions-initial.json");
const passState = (): M4State => load("ai-m4-versions-pass.json");

const failed = (result: CheckResult): string[] => result.checks.filter((c) => !c.ok).map((c) => c.name);
const detailOf = (result: CheckResult, name: string): string =>
  result.checks.find((c) => c.name === name)?.detail ?? "";

function trackId(state: M4State, name: string): string {
  const found = state.project.tracks.find((t) => t.name === name);
  if (!found) throw new Error(`no track ${name}`);
  return found.id;
}
/** The (only) volume lane of the pass fixture: Chords. */
function chordsLane(state: M4State): M4Lane {
  const found = state.volumeLanes?.find((l) => l.trackId === trackId(state, "Chords"));
  if (!found) throw new Error("no Chords volume lane");
  return found.lane;
}
const setPoints = (state: M4State, points: [number, number][]): void => {
  chordsLane(state).points = points.map(([beat, value]) => ({ beat, value, curve: 0 }));
};
const beforeToAfter = (state: M4State): M4Diff => state.diffs?.beforeToAfter as M4Diff;

describe("T-088 m4-versions checker", () => {
  it("T-088 AC2 the checker fails every rule on the unchanged prepared project", () => {
    const state = initialState();
    // The fixture really is the prepared project: three tracks with a Verse and a Chorus clip, nothing else.
    expect(state.project.tracks.map((t) => [t.name, (t.clips as { name: string }[]).map((c) => c.name)])).toEqual([
      ["Drums", ["Verse", "Chorus"]],
      ["Bass", ["Verse", "Chorus"]],
      ["Chords", ["Verse", "Chorus"]],
    ]);
    expect(state.versions).toEqual({ versions: [] });
    const result = checkM4Versions(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toEqual(Object.values(CHECKS));
    expect(detailOf(result, CHECKS.versions)).toBe("no version 'before', no version 'after' (versions: none)");
    expect(detailOf(result, CHECKS.rise)).toBe("no version 'after'");
    expect(detailOf(result, CHECKS.mp3)).toMatch(/^no file at .*after\.mp3$/);
  });

  it("T-088 AC1 the project after the requested steps (scripted through MCP tools) passes", () => {
    const result = checkM4Versions(passState());
    expect(failed(result)).toEqual([]);
    expect(result.ok).toBe(true);
    expect(result.checks.map((c) => c.name)).toEqual(Object.values(CHECKS));
    expect(detailOf(result, CHECKS.versions)).toBe('before = v1, after = v2 (versions: v1 "before", v2 "after")');
    expect(detailOf(result, CHECKS.rise)).toBe("Chords volume -6 -> 0 dB (+6 dB)");
    expect(detailOf(result, CHECKS.diff)).toBe(
      'Automation of volume on track "Chords" added (2 points) (the agent compared: diff_versions x1, toggle_ab_version x0)',
    );
    expect(detailOf(result, CHECKS.mp3)).toMatch(
      /after\.mp3: MPEG-1 Layer III, 320 kbps, 48000 Hz, joint stereo, 808 frames = 19\.39 s \(song 19\.2 s\), Info tag$/,
    );
  });

  describe("T-088 AC2 versions rule", () => {
    it("fails on a project without the 'after' version", () => {
      const state = passState();
      state.versions = {
        ...state.versions,
        versions: (state.versions?.versions ?? []).filter((v) => v.name !== "after"),
      };
      delete state.diffs?.beforeToAfter;
      delete state.diffs?.afterToCurrent;
      const result = checkM4Versions(state);
      expect(failed(result)).toEqual([CHECKS.versions, CHECKS.rise, CHECKS.diff]);
      expect(detailOf(result, CHECKS.versions)).toBe(`no version 'after' (versions: v1 "before")`);
    });

    it("fails without the 'before' version", () => {
      const state = passState();
      state.versions = { versions: (state.versions?.versions ?? []).filter((v) => v.name !== "before") };
      delete state.diffs?.beforeToAfter;
      const result = checkM4Versions(state);
      expect(failed(result)).toEqual([CHECKS.versions, CHECKS.diff]);
      expect(detailOf(result, CHECKS.versions)).toBe(`no version 'before' (versions: v2 "after")`);
    });

    it("fails when 'after' was saved before 'before'", () => {
      const state = passState();
      for (const v of state.versions?.versions ?? []) v.name = v.name === "after" ? "before" : "after";
      expect(failed(checkM4Versions(state))).toContain(CHECKS.versions);
      expect(detailOf(checkM4Versions(state), CHECKS.versions)).toBe("'after' (v1) was saved before 'before' (v2)");
    });

    it("does not count an automatic version named 'after'", () => {
      const state = passState();
      const after = state.versions?.versions?.find((v) => v.name === "after");
      if (after) after.auto = true;
      expect(failed(checkM4Versions(state))).toContain(CHECKS.versions);
    });

    it("matches names case-insensitively and trimmed, the last saved one if several", () => {
      const state = passState();
      const versions = state.versions?.versions ?? [];
      for (const v of versions) v.name = v.name === "after" ? " After " : "BEFORE";
      expect(checkM4Versions(state).ok).toBe(true);
      expect(
        findVersion(
          [
            { id: "v1", name: "after", auto: false, timestamp: "" },
            { id: "v3", name: "after", auto: false, timestamp: "" },
          ],
          "after",
        )?.id,
      ).toBe("v3");
    });

    it("fails when list_versions failed", () => {
      const state = passState();
      state.versions = { error: { code: "no_path", message: "never saved" } };
      expect(detailOf(checkM4Versions(state), CHECKS.versions)).toContain("list_versions failed");
    });
  });

  describe("T-088 AC1 rise rule (volume automation over the last 2 bars, beats 24-32)", () => {
    it.each<[string, [number, number][], boolean]>([
      [
        "a rise -6 -> 0 dB over beats 24-32",
        [
          [24, -6],
          [32, 0],
        ],
        true,
      ],
      [
        "a rise of exactly 1 dB (boundary)",
        [
          [24, -6],
          [32, -5],
        ],
        true,
      ],
      [
        "a rise of 0.9 dB",
        [
          [24, -6],
          [32, -5.1],
        ],
        false,
      ],
      [
        "a fall",
        [
          [24, 0],
          [32, -6],
        ],
        false,
      ],
      [
        "flat",
        [
          [24, -6],
          [32, -6],
        ],
        false,
      ],
      [
        "a rise with a dip in between",
        [
          [24, -6],
          [28, -9],
          [32, 0],
        ],
        false,
      ],
      [
        "a rise in steps",
        [
          [24, -6],
          [26, -6],
          [28, -3],
          [30, -3],
          [32, 0],
        ],
        true,
      ],
      [
        "a rise that starts earlier and goes on to beat 32",
        [
          [16, -12],
          [32, 0],
        ],
        true,
      ],
      [
        "a rise only before the last 2 bars, flat in them",
        [
          [16, -12],
          [24, 0],
          [32, 0],
        ],
        false,
      ],
      [
        "a jump at beat 24 and flat after it",
        [
          [24, -12],
          [24, 0],
          [32, 0],
        ],
        false,
      ],
      [
        "a rise ending at beat 30, then held",
        [
          [24, -6],
          [30, 0],
        ],
        true,
      ],
      [
        "a rise that falls back at beat 32 (jump)",
        [
          [24, -6],
          [32, 0],
          [32, -6],
        ],
        true,
      ],
      [
        "a rise after the song (beats 32-40)",
        [
          [32, -6],
          [40, 0],
        ],
        false,
      ],
    ])("%s -> pass = %s", (_label, points, ok) => {
      const state = passState();
      setPoints(state, points);
      expect(failed(checkM4Versions(state)).includes(CHECKS.rise)).toBe(!ok);
    });

    it("fails when the lane is disabled", () => {
      const state = passState();
      chordsLane(state).enabled = false;
      expect(detailOf(checkM4Versions(state), CHECKS.rise)).toBe("Chords volume -6 -> 0 dB (+6 dB): disabled");
    });

    it("fails on a muted track, a return track and a track without a clip in the last 2 bars", () => {
      for (const change of ["muted", "return", "no clip"]) {
        const state = passState();
        const track = state.project.tracks.find((t) => t.name === "Chords");
        if (!track) throw new Error("no Chords");
        if (change === "muted") track.muted = true;
        if (change === "return") track.kind = "return";
        if (change === "no clip") track.clips = (track.clips as { name: string }[]).filter((c) => c.name !== "Chorus");
        const result = checkM4Versions(state);
        // Without a rising lane the diff rule accepts any listed volume automation change (the rise rule fails).
        expect(failed(result)).toEqual([CHECKS.rise]);
        expect(detailOf(result, CHECKS.rise)).toContain(
          { muted: "muted track", return: "return track", "no clip": "no clip in the last 2 bars" }[change],
        );
      }
    });

    it("passes with a rise on the master volume", () => {
      const state = passState();
      const lane = state.volumeLanes?.[0];
      if (!lane) throw new Error("no lane");
      lane.trackId = "master";
      const change = beforeToAfter(state).changes[0];
      if (change) change.trackId = "master";
      expect(checkM4Versions(state).ok).toBe(true);
      expect(detailOf(checkM4Versions(state), CHECKS.rise)).toBe("master volume -6 -> 0 dB (+6 dB)");
    });

    it("fails without any volume automation (e.g. only pan was automated)", () => {
      const state = passState();
      state.volumeLanes = [];
      const result = checkM4Versions(state);
      expect(failed(result)).toEqual([CHECKS.rise]);
      expect(detailOf(result, CHECKS.rise)).toBe("no volume automation in the project");
    });

    it("fails when the open project's automation differs from 'after' (changed after saving, or switched away)", () => {
      const state = passState();
      const diff = state.diffs?.afterToCurrent as M4Diff;
      diff.changes = [
        { kind: "automationRemoved", description: 'Automation of volume on track "Chords" removed', target: "volume" },
      ];
      const result = checkM4Versions(state);
      expect(failed(result)).toEqual([CHECKS.rise]);
      expect(detailOf(result, CHECKS.rise)).toBe(
        "the open project's automation differs from 'after' (Automation of volume on track \"Chords\" removed); the checker reads 'after' from the open project",
      );
    });

    it("ignores other differences between 'after' and the open project (e.g. a volume change)", () => {
      const state = passState();
      (state.diffs?.afterToCurrent as M4Diff).changes = [
        { kind: "mixer", description: "volume", property: "volumeDb" },
      ];
      expect(checkM4Versions(state).ok).toBe(true);
    });
  });

  describe("T-088 AC1 diff rule (version.diff before -> after)", () => {
    it("fails when the diff lists no volume automation change ('before' saved after the automation)", () => {
      const state = passState();
      Object.assign(beforeToAfter(state), { changes: [], changeCount: 0, summary: "No changes" });
      const result = checkM4Versions(state);
      expect(failed(result)).toEqual([CHECKS.diff]);
      expect(detailOf(result, CHECKS.diff)).toBe(
        'no volume automation change; summary: "No changes" (the agent compared: diff_versions x1, toggle_ab_version x0)',
      );
    });

    it("fails when the listed change is on another track than the rising lane", () => {
      const state = passState();
      const change = beforeToAfter(state).changes[0];
      if (change) change.trackId = trackId(state, "Bass");
      expect(detailOf(checkM4Versions(state), CHECKS.diff)).toMatch(/^no volume automation change on the rising lane/);
    });

    it("accepts changed points, not a switched-on lane", () => {
      const state = passState();
      const change = beforeToAfter(state).changes[0];
      if (!change) throw new Error("no change");
      Object.assign(change, { kind: "automationChanged", property: "points" });
      expect(checkM4Versions(state).ok).toBe(true);
      change.property = "enabled";
      expect(failed(checkM4Versions(state))).toEqual([CHECKS.diff]);
    });

    it("does not require the agent's own comparison, but reports it (without a transcript: nothing)", () => {
      const state = passState();
      delete state.toolCalls;
      expect(detailOf(checkM4Versions(state), CHECKS.diff)).toBe(
        'Automation of volume on track "Chords" added (2 points)',
      );
    });
  });

  describe("T-088 AC1 MP3 rule", () => {
    const mp3Of = (state: M4State) => {
      if (!state.mp3) throw new Error("no mp3");
      return state.mp3;
    };
    it.each<[string, (state: M4State) => void, RegExp]>([
      ["no baseline", (s) => delete s.baseline, /^no baseline with the export path/],
      ["no file", (s) => (mp3Of(s).exists = false), /^no file at /],
      ["another file was read", (s) => (mp3Of(s).path = "/elsewhere/after.mp3"), /was not read$/],
      ["192 kbps", (s) => (mp3Of(s).bitratesKbps = [192]), /: bit rate 192 kbps, not 320 CBR$/],
      ["VBR (several bit rates)", (s) => (mp3Of(s).bitratesKbps = [256, 320]), /bit rate 256\/320 kbps/],
      ["MPEG-2", (s) => (mp3Of(s).version = 2), /MPEG-2 Layer III, not MPEG-1 Layer III/],
      ["32 kHz", (s) => (mp3Of(s).sampleRate = 32000), /: sample rate 32000$/],
      ["shorter than the song (only the chorus)", (s) => (mp3Of(s).durationSeconds = 9.6), /shorter than the song$/],
      [
        "not an MP3 (a WAV with an .mp3 name)",
        (s) =>
          (s.mp3 = { path: mp3Of(s).path, exists: true, ...parseMp3(new TextEncoder().encode("RIFF....WAVEfmt ")) }),
        /: not an MP3 \(no MPEG audio Layer III frame header at byte 0\)$/,
      ],
      [
        "garbage after the frames",
        (s) => Object.assign(mp3Of(s), { ok: false, error: "12 bytes after frame 9 are not an MPEG frame" }),
        /12 bytes after/,
      ],
    ])("fails: %s", (_label, change, detail) => {
      const state = passState();
      change(state);
      const result = checkM4Versions(state);
      expect(failed(result)).toEqual([CHECKS.mp3]);
      expect(detailOf(result, CHECKS.mp3)).toMatch(detail);
    });

    it("passes at 44.1 kHz and at exactly the song length minus 0.1 s", () => {
      const state = passState();
      Object.assign(mp3Of(state), { sampleRate: 44100, durationSeconds: 19.1 });
      expect(checkM4Versions(state).ok).toBe(true);
    });
  });
});

describe("T-088 lane evaluation", () => {
  const pts = (list: [number, number][]) => list.map(([beat, value]) => ({ beat, value, curve: 0 }));
  it("interpolates between points, holds before the first and after the last, and splits jumps by side", () => {
    const points = pts([
      [8, -10],
      [16, 0],
      [16, -6],
    ]);
    expect(laneValueAt(points, 0, "right")).toBe(-10);
    expect(laneValueAt(points, 12, "right")).toBe(-5);
    expect(laneValueAt(points, 16, "left")).toBe(0);
    expect(laneValueAt(points, 16, "right")).toBe(-6);
    expect(laneValueAt(points, 20, "left")).toBe(-6);
    expect(laneRise(points, { start: 8, end: 16 })).toEqual({ start: -10, end: 0, rise: 10, falls: false });
    expect(laneRise(points, { start: 8, end: 20 }).falls).toBe(true);
  });
});

/** One MPEG-1 Layer III frame header + zero payload (joint stereo, 48 kHz unless given). */
function frame(kbps: number, { sampleRateIndex = 1, padding = 0, version = 3, info = false } = {}): Uint8Array {
  const kbpsIndex = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320].indexOf(kbps);
  const sampleRate = [44100, 48000, 32000][sampleRateIndex] ?? 48000;
  const length = Math.floor((144 * kbps * 1000) / sampleRate) + padding;
  const bytes = new Uint8Array(length);
  bytes.set([
    0xff,
    0xe0 | (version << 3) | (1 << 1) | 1,
    (kbpsIndex << 4) | (sampleRateIndex << 2) | (padding << 1),
    1 << 6,
  ]);
  if (info) bytes.set(new TextEncoder().encode("Info"), 4 + 32);
  return bytes;
}
const concat = (...parts: Uint8Array[]): Uint8Array => {
  const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
  let at = 0;
  for (const part of parts) {
    out.set(part, at);
    at += part.length;
  }
  return out;
};
/** An ID3v2.3 tag header with `size` bytes of (zero) frames. */
const id3v2 = (size: number): Uint8Array =>
  concat(
    new Uint8Array([
      0x49,
      0x44,
      0x33,
      3,
      0,
      0,
      (size >> 21) & 0x7f,
      (size >> 14) & 0x7f,
      (size >> 7) & 0x7f,
      size & 0x7f,
    ]),
    new Uint8Array(size),
  );

describe("T-088 MP3 frame parser", () => {
  it("reads a 320 kbps frame header", () => {
    expect(readFrameHeader(frame(320), 0)).toEqual({
      version: 1,
      layer: 3,
      bitrateKbps: 320,
      sampleRate: 48000,
      padding: 0,
      length: 960,
      samplesPerFrame: 1152,
      channelMode: "joint stereo",
    });
    expect(readFrameHeader(frame(320, { sampleRateIndex: 0, padding: 1 }), 0)?.length).toBe(1045);
  });

  it("parses a CBR file with an ID3v2 tag, an Info frame and a trailing ID3v1 tag", () => {
    const tag1 = concat(new TextEncoder().encode("TAG"), new Uint8Array(125));
    const file = concat(id3v2(300), frame(320, { info: true }), ...Array.from({ length: 50 }, () => frame(320)), tag1);
    expect(parseMp3(file)).toEqual({
      ok: true,
      id3v2Bytes: 310,
      firstFrameOffset: 310,
      version: 1,
      layer: 3,
      sampleRate: 48000,
      channelMode: "joint stereo",
      tag: "Info",
      bitratesKbps: [320],
      frames: 51,
      audioFrames: 50,
      durationSeconds: 1.2,
      trailingBytes: 0,
    });
  });

  it("reports every bit rate of a VBR file and the version of an MPEG-2 file", () => {
    expect(parseMp3(concat(frame(320), frame(192), frame(320))).bitratesKbps).toEqual([192, 320]);
    expect(parseMp3(frame(64, { version: 2 })).version).toBe(2);
  });

  it("is not ok for a non-MP3 file, a file without audio frames or garbage after the frames", () => {
    expect(parseMp3(new TextEncoder().encode("RIFF1234WAVEfmt ")).error).toBe(
      "no MPEG audio Layer III frame header at byte 0",
    );
    expect(parseMp3(frame(320, { info: true })).error).toBe("no audio frames");
    const garbage = parseMp3(concat(frame(320), frame(320), new Uint8Array(12)));
    expect(garbage).toMatchObject({ ok: false, frames: 2, trailingBytes: 12 });
    expect(garbage.error).toBe("12 bytes after frame 2 are not an MPEG frame");
  });
});

describe("T-088 check.mjs m4-versions on a saved state (no engine)", () => {
  const checkFile = (state: M4State): { status: number | null; stdout: string } => {
    const dir = mkdtempSync(join(tmpdir(), "vibe-t088-unit-"));
    try {
      const file = join(dir, "state.json");
      writeFileSync(file, JSON.stringify(state));
      const result = spawnSync(process.execPath, [join(aiDir, "check.mjs"), "m4-versions", "--state", file], {
        encoding: "utf8",
      });
      return { status: result.status, stdout: result.stdout };
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  };

  it("T-088 AC2 exits 1 and prints FAIL for the prepared project", () => {
    const result = checkFile(initialState());
    expect(result.status).toBe(1);
    expect(result.stdout).toContain(`FAIL  ${CHECKS.versions}`);
    expect(result.stdout).toContain("Result: FAIL");
  });

  it("T-088 AC1 exits 0 and prints PASS for the project after the steps", () => {
    const result = checkFile(passState());
    expect(result.status).toBe(0);
    for (const name of Object.values(CHECKS)) expect(result.stdout).toContain(`PASS  ${name}`);
  });
});

describe("T-088 prompt of m4-versions", () => {
  const prompt = (...args: string[]) =>
    spawnSync(process.execPath, [join(aiDir, "prompt.mjs"), "m4-versions", ...args], { encoding: "utf8" });

  it("T-088 AC1 fills in the export path that the setup's baseline names", () => {
    const setupDir = join(tmpdir(), "vibe-t088-setup");
    const result = prompt("--setup-dir", setupDir);
    expect(result.status, result.stderr).toBe(0);
    expect(result.stdout).toContain(`\n${join(setupDir, ...M4_VERSIONS_PROJECT.exportPath)}\n`);
    expect(result.stdout).not.toContain("{{");
    expect(result.stdout).toContain('version named "before"');
    expect(result.stdout).toContain('version named "after"');
    expect(result.stdout).toContain("320 kbps");
    // A natural request: no tool names, ids or beat numbers.
    for (const word of ["save_version", "diff_versions", "export_audio", "automation_", "beat"])
      expect(result.stdout).not.toContain(word);
  });

  it("T-088 refuses to print the prompt without --setup-dir (the path would be missing)", () => {
    const result = prompt();
    expect(result.status).toBe(2);
    expect(result.stderr).toContain("this prompt needs --setup-dir");
  });
});
