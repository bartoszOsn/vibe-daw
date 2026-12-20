// T-037: unit tests of the real-AI scenario checker tests/ai/lib/m1LoopChecker.mjs (scenario tests/ai/m1-loop.md).
// No engine: the checker is a pure function over { project (get_project), notes (list_notes per clip) }.
// The correct project is the hand-made test/fixtures/ai-m1-loop-pass.json (kept out of tests/ai so an agent
// running the scenario does not stumble on the answer); each wrong project is that fixture with one deliberate
// defect.
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { describe, expect, it } from "vitest";
import {
  checkM1Loop,
  noteName,
  type CheckResult,
  type CheckerNote,
  type CheckerState,
  type CheckerTrack,
} from "../../tests/ai/lib/m1LoopChecker.mjs";
import { mcpServerDir, repoRoot } from "./helpers.js";

const aiDir = join(repoRoot, "tests", "ai");
const fixturePath = join(mcpServerDir, "test", "fixtures", "ai-m1-loop-pass.json");

function correctState(): CheckerState {
  return JSON.parse(readFileSync(fixturePath, "utf8")) as CheckerState;
}

function track(state: CheckerState, name: string): CheckerTrack {
  const found = state.project.tracks.find((t) => t.name === name);
  if (!found) throw new Error(`no track ${name}`);
  return found;
}

/** Notes of the first clip of a track (the fixture has one clip per track). */
function notesOf(state: CheckerState, name: string): CheckerNote[] {
  const clip = track(state, name).clips[0];
  if (!clip) throw new Error(`track ${name} has no clip`);
  const notes = state.notes[clip.id];
  if (!notes) throw new Error(`no notes for clip ${clip.id}`);
  return notes;
}

function failed(result: CheckResult): string[] {
  return result.checks.filter((check) => !check.ok).map((check) => check.name);
}

function detailOf(result: CheckResult, namePart: string): string {
  return result.checks.find((check) => check.name.includes(namePart))?.detail ?? "";
}

describe("T-037 m1-loop checker", () => {
  it("T-037 AC1 the hand-made correct project passes every check", () => {
    const result = checkM1Loop(correctState());
    expect(failed(result)).toEqual([]);
    expect(result.ok).toBe(true);
    expect(result.checks.map((check) => check.name)).toEqual([
      "tempo is 100 BPM",
      ">= 2 MIDI tracks with an instrument",
      "every MIDI track that plays notes has an instrument",
      "a track plays C, Am, F, G (one chord per bar, bars 1-4)",
      "a track plays a bass line below C4 (octave <= 3) in bars 1-4",
      "chords and bass are on two different tracks",
    ]);
  });

  it("T-037 AC2 fails on tempo 120", () => {
    const state = correctState();
    state.project.tempoBpm = 120;
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toEqual(["tempo is 100 BPM"]);
    expect(detailOf(result, "tempo")).toBe("tempoBpm = 120");
  });

  it("T-037 AC2 fails on a wrong chord (bar 2 A minor -> A major, C# not in C major)", () => {
    const state = correctState();
    const c = notesOf(state, "Chords").find((note) => note.start === 4 && note.pitch === 60);
    if (!c) throw new Error("fixture changed");
    c.pitch = 61;
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toContain("a track plays C, Am, F, G (one chord per bar, bars 1-4)");
    expect(detailOf(result, "C, Am, F, G")).toContain("bar 2 (Am {C E A})");
    expect(detailOf(result, "C, Am, F, G")).toContain("missing {C}");
  });

  it("T-037 AC2 fails when the chords are in the wrong order (G and F swapped)", () => {
    const state = correctState();
    for (const note of notesOf(state, "Chords")) {
      if (note.start === 8) note.start = 12;
      else if (note.start === 12) note.start = 8;
    }
    const result = checkM1Loop(state);
    expect(failed(result)).toEqual([
      "a track plays C, Am, F, G (one chord per bar, bars 1-4)",
      "chords and bass are on two different tracks",
    ]);
  });

  it("T-037 AC2 fails on a chromatic note (G7 with an added Ab)", () => {
    const state = correctState();
    notesOf(state, "Chords").push({ id: "x1", pitch: 68, start: 12, length: 1, velocity: 80, muted: false });
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(detailOf(result, "C, Am, F, G")).toContain("{G#} not in C major");
  });

  it("T-037 AC2 fails when a bar holds two chords at once (more than 1 extra pitch class)", () => {
    const state = correctState();
    // Bar 1 plays C and F together: C E G + F A.
    notesOf(state, "Chords").push(
      { id: "x1", pitch: 65, start: 0, length: 4, velocity: 80, muted: false },
      { id: "x2", pitch: 69, start: 0, length: 4, velocity: 80, muted: false },
    );
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(detailOf(result, "C, Am, F, G")).toContain("2 pitch classes outside the triad");
  });

  it("T-037 AC2 fails when the bass is too high (a note at C4 = MIDI 60)", () => {
    const state = correctState();
    const first = notesOf(state, "Bass")[0];
    if (!first) throw new Error("fixture changed");
    first.pitch = 60;
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toContain("a track plays a bass line below C4 (octave <= 3) in bars 1-4");
    expect(detailOf(result, "bass line")).toContain("bar 1: notes at or above C4 (C4)");
  });

  it("T-037 AC2 B3 (MIDI 59) is still a valid bass note, C4 (60) is not", () => {
    expect(noteName(59)).toBe("B3");
    expect(noteName(60)).toBe("C4");
    const state = correctState();
    const first = notesOf(state, "Bass")[0];
    if (!first) throw new Error("fixture changed");
    first.pitch = 59;
    expect(checkM1Loop(state).ok).toBe(true);
  });

  it("T-037 AC2 fails when the bass line misses a bar", () => {
    const state = correctState();
    const bass = track(state, "Bass").clips[0];
    if (!bass) throw new Error("fixture changed");
    state.notes[bass.id] = notesOf(state, "Bass").filter((note) => note.start < 12);
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(detailOf(result, "bass line")).toContain("bar 4: no notes");
  });

  it("T-037 AC2 fails with a single track (chords and bass on one track)", () => {
    const state = correctState();
    const chords = track(state, "Chords");
    const chordClip = chords.clips[0];
    const bassClip = track(state, "Bass").clips[0];
    if (!chordClip || !bassClip) throw new Error("fixture changed");
    state.notes[chordClip.id] = [...notesOf(state, "Chords"), ...notesOf(state, "Bass")];
    state.notes = Object.fromEntries(Object.entries(state.notes).filter(([clipId]) => clipId !== bassClip.id));
    state.project.tracks = [chords];
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toEqual([
      ">= 2 MIDI tracks with an instrument",
      "a track plays a bass line below C4 (octave <= 3) in bars 1-4",
      "chords and bass are on two different tracks",
    ]);
  });

  it("T-037 AC2 fails when the bass track has no instrument", () => {
    const state = correctState();
    track(state, "Bass").devices = [];
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(failed(result)).toEqual([
      ">= 2 MIDI tracks with an instrument",
      "every MIDI track that plays notes has an instrument",
      "a track plays a bass line below C4 (octave <= 3) in bars 1-4",
      "chords and bass are on two different tracks",
    ]);
    expect(detailOf(result, "every MIDI track")).toBe('no instrument on "Bass" (t2)');
  });

  it("T-037 AC2 fails on an empty project", () => {
    const result = checkM1Loop({ project: { tempoBpm: 120, tracks: [] }, notes: {} });
    expect(result.ok).toBe(false);
    expect(failed(result)).toHaveLength(5); // all but "every MIDI track that plays notes has an instrument"
  });

  it("T-037 AC1 muted clips, muted notes and notes beyond the clip end do not count", () => {
    // Muting the chord clip silences the chords.
    const mutedClip = correctState();
    const chordClip = track(mutedClip, "Chords").clips[0];
    if (!chordClip) throw new Error("fixture changed");
    chordClip.muted = true;
    expect(checkM1Loop(mutedClip).ok).toBe(false);

    // A muted chromatic note is ignored.
    const mutedNote = correctState();
    notesOf(mutedNote, "Chords").push({ id: "x1", pitch: 61, start: 0, length: 4, velocity: 80, muted: true });
    expect(checkM1Loop(mutedNote).ok).toBe(true);

    // A clip of 3 bars cuts off the G chord.
    const shortClip = correctState();
    const keys = track(shortClip, "Chords").clips[0];
    if (!keys) throw new Error("fixture changed");
    keys.length = 12;
    expect(detailOf(checkM1Loop(shortClip), "C, Am, F, G")).toContain("bar 4 (G {D G B}) has {}");
  });

  it("T-037 AC1 accepts other valid voicings: arpeggios, 7ths, two clips, notes ending exactly on the bar line", () => {
    const state = correctState();
    const chords = track(state, "Chords");
    const clip = chords.clips[0];
    if (!clip) throw new Error("fixture changed");
    // Bars 1-2 as an arpeggiated clip (eighths) with a 7th in bar 2 (G = Am7), bars 3-4 as block chords in
    // a second clip starting at bar 3.
    clip.length = 8;
    const arpeggio = (start: number, pitches: number[]): CheckerNote[] =>
      Array.from({ length: 8 }, (_, i) => ({
        id: `a${start}-${i}`,
        pitch: pitches[i % pitches.length] ?? 0,
        start: start + i * 0.5,
        length: 0.5,
        velocity: 90,
        muted: false,
      }));
    state.notes[clip.id] = [...arpeggio(0, [48, 52, 55, 60]), ...arpeggio(4, [45, 48, 52, 55])];
    chords.clips.push({ ...clip, id: "c3", start: 8, length: 8 });
    state.notes["c3"] = [53, 57, 60, 55 + 12, 59, 62].map((pitch, i) => ({
      id: `b${i}`,
      pitch,
      start: i < 3 ? 0 : 4,
      length: 4,
      velocity: 80,
      muted: false,
    }));
    const result = checkM1Loop(state);
    expect(failed(result)).toEqual([]);
  });

  it("T-037 AC1 honours the time signature for bar boundaries (3/4: bars are 3 beats)", () => {
    const state = correctState();
    state.project.timeSignature = { numerator: 3, denominator: 4 };
    // In 3/4 the 4-beat chords of the 4/4 fixture are read in 3-beat bars: bar 4 = beats 9-12 holds only
    // the F chord (beats 8-12), and the G chord (beats 12-16) falls into bar 5.
    const result = checkM1Loop(state);
    expect(result.ok).toBe(false);
    expect(detailOf(result, "C, Am, F, G")).toContain('"Chords" (t1): bar 4 (G {D G B}) has {C F A}: missing {D G B}');
  });
});

describe("T-037 check.mjs CLI on a saved state (no engine)", () => {
  function runCheck(state: CheckerState): { status: number | null; stdout: string } {
    const dir = mkdtempSync(join(tmpdir(), "vibe-t037-"));
    try {
      const file = join(dir, "state.json");
      writeFileSync(file, JSON.stringify(state));
      const result = spawnSync(process.execPath, [join(aiDir, "check.mjs"), "m1-loop", "--state", file], {
        encoding: "utf8",
      });
      return { status: result.status, stdout: result.stdout };
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  }

  it("T-037 AC1 exits 0 and prints PASS for the correct project", () => {
    const { status, stdout } = runCheck(correctState());
    expect(stdout).toContain("Result: PASS");
    expect(status).toBe(0);
  });

  it("T-037 AC2 exits 1 and prints the failing check for tempo 120", () => {
    const state = correctState();
    state.project.tempoBpm = 120;
    const { status, stdout } = runCheck(state);
    expect(stdout).toContain("FAIL  tempo is 100 BPM  -- tempoBpm = 120");
    expect(stdout).toContain("Result: FAIL");
    expect(status).toBe(1);
  });
});

describe("T-037 prompt.mjs (no engine)", () => {
  const prompt = (...args: string[]): string =>
    spawnSync(process.execPath, [join(aiDir, "prompt.mjs"), "m1-loop", ...args], {
      encoding: "utf8",
      env: { ...process.env, VIBE_ENGINE_URL: "ws://127.0.0.1:7999" },
    }).stdout;

  it("T-037 AC1 sends only the Prompt section of the scenario, not the expected result", () => {
    const text = prompt();
    expect(text).toContain("Create a 4-bar loop at 100 BPM");
    expect(text).not.toContain("Expected result");
    expect(text).not.toContain("mcp-call.mjs");
  });

  it("T-037 AC1 the bridge prompt tells the agent to use only the bridge and not to read tests/ai", () => {
    const text = prompt("--bridge");
    expect(text).toContain("Create a 4-bar loop at 100 BPM");
    expect(text).toContain(`VIBE_ENGINE_URL=ws://127.0.0.1:7999 node ${join(aiDir, "mcp-call.mjs")} --list`);
    expect(text).toContain("nothing under tests/ai/ besides");
    expect(text).not.toContain("Expected result");
  });
});
