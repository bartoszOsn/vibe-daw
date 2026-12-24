// T-170: which live note commands the piano roll sends, and its remembered settings.
import { describe, expect, it } from "vitest";
import type { EngineClient } from "../src/engine/rpcClient";
import { NotePreview } from "../src/pianoroll/notePreview";
import { defaultPianoRollSettings, parsePianoRollSettings } from "../src/pianoroll/pianoRollSettings";

/** Records the calls as e.g. "on 60", "play 62", "off 60"; answer() settles the oldest unanswered start. */
function setup() {
  const calls: string[] = [];
  const starts: { resolve: () => void; reject: (error: Error) => void }[] = [];
  const names: Record<string, string> = {
    "track.noteOn": "on",
    "track.playNote": "play",
    "track.noteOff": "off",
  };
  const client = {
    call(method: string, params: { trackId: string; pitch: number }): Promise<unknown> {
      expect(params.trackId).toBe("t1");
      calls.push(`${names[method] ?? method} ${String(params.pitch)}`);
      if (method === "track.noteOff") return Promise.resolve({ stopped: true });
      return new Promise((resolve, reject) => {
        starts.push({ resolve: () => resolve({}), reject });
      });
    },
  } as unknown as EngineClient;
  const settle = () => new Promise((resolve) => setTimeout(resolve, 0));
  return {
    calls,
    preview: new NotePreview(client, "t1"),
    answer: async () => {
      starts.shift()?.resolve();
      await settle();
    },
    refuse: async () => {
      starts.shift()?.reject(new Error("no instrument"));
      await settle();
    },
  };
}

describe("T-170 AC2 note preview", () => {
  it("sounds a key until release and changes the note while gliding", async () => {
    const { calls, preview, answer } = setup();
    preview.press(60);
    await answer();
    preview.glide(62);
    await answer();
    preview.release();
    preview.glide(64); // not pressed any more
    expect(calls).toEqual(["on 60", "off 60", "on 62", "off 62"]);
  });

  it("releases a key at once, also before its start is answered", async () => {
    const { calls, preview, answer } = setup();
    preview.press(60);
    preview.glide(62);
    preview.release();
    expect(calls).toEqual(["on 60", "off 60"]);
    await answer(); // the skipped 62 must not start now
    expect(calls).toEqual(["on 60", "off 60"]);
  });

  it("skips the pitches in between while the engine is slower than the mouse", async () => {
    const { calls, preview, answer } = setup();
    preview.press(60);
    for (let pitch = 61; pitch <= 90; pitch++) preview.glide(pitch);
    await answer();
    await answer();
    preview.stop();
    expect(calls).toEqual(["on 60", "off 60", "on 90", "off 90"]);

    const moved = setup();
    for (let pitch = 61; pitch <= 70; pitch++) moved.preview.slide(pitch, 80);
    await moved.answer();
    await moved.answer();
    expect(moved.calls).toEqual(["play 61", "off 61", "play 70"]);
  });

  it("does not strike a note again when the mouse is back on it before the answer", async () => {
    const { calls, preview, answer } = setup();
    preview.press(60);
    preview.glide(62);
    preview.glide(60);
    await answer();
    expect(calls).toEqual(["on 60"]);
  });

  it("plays drawn notes at once, also two of the same pitch", () => {
    const { calls, preview } = setup();
    preview.strike(60, 100);
    preview.strike(60, 100);
    preview.strike(64, 100);
    expect(calls).toEqual(["play 60", "play 60", "off 60", "play 64"]);
  });

  it("stop drops a short note that has not started", async () => {
    const { calls, preview, answer } = setup();
    preview.slide(60, 100);
    preview.slide(62, 100);
    preview.stop();
    await answer();
    expect(calls).toEqual(["play 60"]);
  });

  it("stays quiet after a refused note and tries again with the next one", async () => {
    const { calls, preview, refuse } = setup();
    preview.press(60);
    await refuse();
    preview.release();
    preview.press(61);
    expect(calls).toEqual(["on 60", "on 61"]);
  });
});

describe("T-170 piano roll settings", () => {
  it("falls back to sound on for missing or broken storage", () => {
    for (const json of [null, "", "{", "null", "[]", '{"notePreview":"no"}'])
      expect(parsePianoRollSettings(json)).toEqual(defaultPianoRollSettings);
    expect(defaultPianoRollSettings.notePreview).toBe(true);
    expect(parsePianoRollSettings('{"notePreview":false}').notePreview).toBe(false);
  });
});
