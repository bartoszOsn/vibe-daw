// Pure helpers of the "Recover unsaved work?" dialog (T-086, RecoveryDialog.tsx).
import type { RecoveryEntry } from "@vibe-daw/schema";

/** True if the UI connects with `?access=read` (the engine refuses every changing command, T-024). */
export function isReadOnlyEngineUrl(engineUrl: string): boolean {
  try {
    return new URL(engineUrl).searchParams.get("access") === "read";
  } catch {
    return false;
  }
}

export function describeRecoveryEntry(entry: RecoveryEntry): string {
  const when = new Date(entry.savedAt);
  const time = Number.isNaN(when.getTime()) ? entry.savedAt : when.toLocaleString();
  const tracks = `${String(entry.trackCount)} ${entry.trackCount === 1 ? "track" : "tracks"}`;
  const text = `"${entry.name}" (${tracks}) has unsaved work from ${time} that was not saved before Vibe DAW stopped.`;
  if (!entry.projectFileNewer) return text;
  return (
    `${text} The project file was saved again after this copy was made: Restore opens the copy as a new, ` +
    `unsaved project (use Save As), and the saved file stays as it is.`
  );
}
