// T-086 review findings #2 and #10: the recovery dialog's text for stale entries and read-only connections.
// T-108: the text for partial recordings.
import { describe, expect, it } from "vitest";
import type { RecoveryEntry } from "@vibe-daw/schema";
import {
  describeRecoveryEntry,
  describeUnrecoveredRecordings,
  isReadOnlyEngineUrl,
} from "../src/files/recoveryText";

const entry: RecoveryEntry = {
  id: "0".repeat(32),
  savedAt: "2026-12-21T10:00:00.000Z",
  name: "Song",
  projectPath: "/home/u/Song.vibe",
  projectFileNewer: false,
  trackCount: 1,
};

describe("T-086 recovery dialog", () => {
  it("warns when the project file was saved after the copy", () => {
    expect(describeRecoveryEntry(entry)).not.toContain("saved again");
    const stale = describeRecoveryEntry({ ...entry, projectFileNewer: true });
    expect(stale).toContain("The project file was saved again after this copy was made");
    expect(stale).toContain("Save As");
  });

  it("T-108 mentions partial recordings that Restore keeps and Discard deletes", () => {
    expect(describeRecoveryEntry(entry)).not.toContain("recording");
    const one = describeRecoveryEntry({
      ...entry,
      partialRecordings: [{ trackId: "t1", trackName: "Voice", start: 4, lengthSeconds: 12.34 }],
    });
    expect(one).toContain('It includes a recording that was cut off on "Voice" (12.3 s)');
    expect(one).toContain("Restore keeps it as a take, Discard deletes it.");
    const two = describeRecoveryEntry({
      ...entry,
      partialRecordings: [
        { trackId: "t1", trackName: "Voice", start: 4, lengthSeconds: 1 },
        { trackId: "t2", trackName: "", start: 4, lengthSeconds: 1 },
      ],
    });
    expect(two).toContain('2 recordings that were cut off on "Voice" (1.0 s), "a track" (1.0 s)');
    expect(two).toContain("Restore keeps them as takes, Discard deletes them.");
  });

  it("T-108 review 1 calls a recording that cannot be read unreadable, not 0.0 s", () => {
    const text = describeRecoveryEntry({
      ...entry,
      partialRecordings: [{ trackId: "t1", trackName: "Voice", start: 4 }],
    });
    expect(text).toContain('cut off on "Voice" (unreadable)');
    expect(text).not.toContain("0.0 s");
  });

  it("T-108 review 1 reports recordings that restore could not recover", () => {
    expect(describeUnrecoveredRecordings([])).toBe("");
    expect(
      describeUnrecoveredRecordings([
        { trackId: "t1", trackName: "Voice", start: 4, problem: "the recorded file is no WAV file" },
      ]),
    ).toBe('The recording on "Voice" could not be recovered: the recorded file is no WAV file.');
  });

  it("recognises read-only engine connections", () => {
    expect(isReadOnlyEngineUrl("ws://127.0.0.1:47800/?access=read")).toBe(true);
    expect(isReadOnlyEngineUrl("ws://127.0.0.1:47800/?access=full")).toBe(false);
    expect(isReadOnlyEngineUrl("ws://127.0.0.1:47800")).toBe(false);
    expect(isReadOnlyEngineUrl("not a url")).toBe(false);
  });
});
