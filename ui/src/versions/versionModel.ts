// Pure helpers of the Versions panel and the A/B button (T-082): display text for versions and the A/B pair,
// and the checks version.save applies to a name and note (ADR-089 limits), so the panel can say what is wrong
// before sending. The engine still validates everything; these only shape what the user sees.
import type { ABComparison, ProjectVersion } from "@vibe-daw/schema";

/** version.save limits (schema/commands/version.save.json, ADR-089). */
export const versionLimits = { nameMax: 128, noteMax: 4000 } as const;

/** The `from`/`to` value of version.diff for the open project's state. */
export const CURRENT_STATE = "current";

/** Why a version name or note cannot be saved, or null if it can. */
export function versionInputProblem(name: string, note: string): string | null {
  if (name.trim().length === 0) return "Enter a name for the version.";
  if (name.length > versionLimits.nameMax)
    return `The name is too long (at most ${String(versionLimits.nameMax)} characters).`;
  if (note.length > versionLimits.noteMax)
    return `The note is too long (at most ${String(versionLimits.noteMax)} characters).`;
  return null;
}

function pad(value: number): string {
  return String(value).padStart(2, "0");
}

/**
 * A version's ISO 8601 timestamp as local date and time, "2026-12-21 14:03" (seconds are not needed to tell
 * versions apart in a list; the full timestamp is in the row's tooltip). Unparsable text is shown as it is.
 */
export function formatVersionTime(timestamp: string): string {
  const date = new Date(timestamp);
  if (Number.isNaN(date.getTime())) return timestamp;
  return (
    `${String(date.getFullYear())}-${pad(date.getMonth() + 1)}-${pad(date.getDate())} ` +
    `${pad(date.getHours())}:${pad(date.getMinutes())}`
  );
}

/** Short label of a version in choosers: "v2 · Chorus with strings". */
export function versionLabel(version: ProjectVersion): string {
  return `${version.id} · ${version.name}`;
}

/** Label of a version id in choosers (falls back to the bare id for a version not in the list). */
export function versionIdLabel(id: string, versions: readonly ProjectVersion[]): string {
  if (id === CURRENT_STATE) return "Current state";
  const version = versions.find((candidate) => candidate.id === id);
  return version === undefined ? id : versionLabel(version);
}

/** Accessible name and tooltip of the transport bar's A/B button. */
export function abButtonText(
  ab: ABComparison | undefined,
  versions: readonly ProjectVersion[],
): { label: string; title: string } {
  if (ab === undefined)
    return {
      label: "A/B: not set",
      title: "A/B comparison: pick versions A and B in the Versions panel first",
    };
  const a = versionIdLabel(ab.a, versions);
  const b = versionIdLabel(ab.b, versions);
  if (ab.active === undefined)
    return { label: "A/B: none active", title: `A: ${a}, B: ${b}. Click to switch to A.` };
  const active = ab.active === "a" ? "A" : "B";
  const other = ab.active === "a" ? "B" : "A";
  return {
    label: `A/B: ${active} active`,
    title: `Playing ${active} (${ab.active === "a" ? a : b}). Click to switch to ${other} (${ab.active === "a" ? b : a}).`,
  };
}

/** Default pair for the A/B choosers: the current A/B pair, else the two newest versions (older in A). */
export function defaultABPair(
  versions: readonly ProjectVersion[],
  ab: ABComparison | undefined,
): { a: string; b: string } {
  if (ab !== undefined) return { a: ab.a, b: ab.b };
  const n = versions.length;
  return { a: versions[n - 2]?.id ?? versions[0]?.id ?? "", b: versions[n - 1]?.id ?? "" };
}
