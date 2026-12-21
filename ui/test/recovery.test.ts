// T-086 review findings #2 and #10: the recovery dialog's text for stale entries and read-only connections.
import { describe, expect, it } from "vitest";
import type { RecoveryEntry } from "@vibe-daw/schema";
import { describeRecoveryEntry, isReadOnlyEngineUrl } from "../src/files/recoveryText";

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

  it("recognises read-only engine connections", () => {
    expect(isReadOnlyEngineUrl("ws://127.0.0.1:47800/?access=read")).toBe(true);
    expect(isReadOnlyEngineUrl("ws://127.0.0.1:47800/?access=full")).toBe(false);
    expect(isReadOnlyEngineUrl("ws://127.0.0.1:47800")).toBe(false);
    expect(isReadOnlyEngineUrl("not a url")).toBe(false);
  });
});
