// Pure helpers of the "Recover unsaved work?" dialog (T-086, RecoveryDialog.tsx).
import type { RecoveryEntry, UnrecoveredRecording } from "@vibe-daw/schema";

/** True if the UI connects with `?access=read` (the engine refuses every changing command, T-024). */
export function isReadOnlyEngineUrl(engineUrl: string): boolean {
  try {
    return new URL(engineUrl).searchParams.get("access") === "read";
  } catch {
    return false;
  }
}

/** T-108: "It includes a recording that was cut off on "Voice" (12.3 s): Restore keeps it as a take, Discard deletes
    it." for an entry with partial recordings; empty otherwise. A recording whose file cannot be read (no
    lengthSeconds) is called unreadable: Restore cannot keep it. */
export function describePartialRecordings(entry: RecoveryEntry): string {
  const takes = entry.partialRecordings ?? [];
  if (takes.length === 0) return "";
  const list = takes
    .map(
      (take) =>
        `"${take.trackName === "" ? "a track" : take.trackName}" (${
          take.lengthSeconds === undefined ? "unreadable" : `${take.lengthSeconds.toFixed(1)} s`
        })`,
    )
    .join(", ");
  const what = takes.length === 1 ? "a recording that was" : `${String(takes.length)} recordings that were`;
  return ` It includes ${what} cut off on ${list}: Restore keeps ${takes.length === 1 ? "it as a take" : "them as takes"}, Discard deletes ${takes.length === 1 ? "it" : "them"}.`;
}

export function describeRecoveryEntry(entry: RecoveryEntry): string {
  const when = new Date(entry.savedAt);
  const time = Number.isNaN(when.getTime()) ? entry.savedAt : when.toLocaleString();
  const tracks = `${String(entry.trackCount)} ${entry.trackCount === 1 ? "track" : "tracks"}`;
  const text =
    `"${entry.name}" (${tracks}) has unsaved work from ${time} that was not saved before Vibe DAW stopped.` +
    describePartialRecordings(entry);
  if (!entry.projectFileNewer) return text;
  return (
    `${text} The project file was saved again after this copy was made: Restore opens the copy as a new, ` +
    `unsaved project (use Save As), and the saved file stays as it is.`
  );
}

/** T-108: what recovery.restore could not recover ("The recording on "Voice" could not be recovered: <problem>"),
    empty if nothing was lost. */
export function describeUnrecoveredRecordings(lost: readonly UnrecoveredRecording[]): string {
  return lost
    .map(
      (take) =>
        `The recording on "${take.trackName === "" ? "a track" : take.trackName}" could not be recovered: ${take.problem}.`,
    )
    .join(" ");
}
