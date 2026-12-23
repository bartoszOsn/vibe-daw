// T-082: text and checks of the Versions panel and the transport bar's A/B button.
import { describe, expect, it } from "vitest";
import type { ProjectVersion } from "@vibe-daw/schema";
import { parseLayout } from "../src/layout/layoutState";
import {
  abButtonText,
  defaultABPair,
  formatVersionTime,
  versionIdLabel,
  versionInputProblem,
  versionLimits,
} from "../src/versions/versionModel";

const versions: ProjectVersion[] = [
  { id: "v1", name: "Intro", timestamp: "2026-12-21T09:05:00.000+00:00", auto: false },
  { id: "v2", name: "Chorus", timestamp: "2026-12-21T10:00:00.000+00:00", auto: false },
  { id: "v3", name: "Before switching to v1", timestamp: "2026-12-21T11:00:00.000+00:00", auto: true },
];

describe("T-082 versions panel model", () => {
  it("checks the version.save name and note limits before sending", () => {
    expect(versionInputProblem("Chorus", "")).toBeNull();
    expect(versionInputProblem("   ", "")).toContain("Enter a name");
    expect(versionInputProblem("x".repeat(versionLimits.nameMax), "")).toBeNull();
    expect(versionInputProblem("x".repeat(versionLimits.nameMax + 1), "")).toContain("too long");
    expect(versionInputProblem("ok", "n".repeat(versionLimits.noteMax + 1))).toContain("note is too long");
  });

  it("formats timestamps as local date and time and keeps unparsable text", () => {
    const local = new Date(2026, 11, 21, 14, 3, 12);
    expect(formatVersionTime(local.toISOString())).toBe("2026-12-21 14:03");
    expect(formatVersionTime("not a time")).toBe("not a time");
  });

  it("labels version ids and the current state", () => {
    expect(versionIdLabel("v2", versions)).toBe("v2 · Chorus");
    expect(versionIdLabel("current", versions)).toBe("Current state");
    expect(versionIdLabel("v9", versions)).toBe("v9");
  });

  it("defaults the A/B pair to the set pair, else the two newest versions", () => {
    expect(defaultABPair(versions, { a: "v1", b: "v2" })).toEqual({ a: "v1", b: "v2" });
    expect(defaultABPair(versions, undefined)).toEqual({ a: "v2", b: "v3" });
    expect(defaultABPair(versions.slice(0, 1), undefined)).toEqual({ a: "v1", b: "v1" });
    expect(defaultABPair([], undefined)).toEqual({ a: "", b: "" });
  });

  it("names the active slot on the A/B button", () => {
    expect(abButtonText(undefined, versions).label).toBe("A/B: not set");
    expect(abButtonText({ a: "v1", b: "v2" }, versions).label).toBe("A/B: none active");
    const a = abButtonText({ a: "v1", b: "v2", active: "a" }, versions);
    expect(a.label).toBe("A/B: A active");
    expect(a.title).toBe("Playing A (v1 · Intro). Click to switch to B (v2 · Chorus).");
    expect(abButtonText({ a: "v1", b: "v2", active: "b" }, versions).label).toBe("A/B: B active");
  });

  it("remembers the Versions tab of the bottom panel", () => {
    expect(parseLayout('{"bottomView":"versions"}').bottomView).toBe("versions");
  });
});
