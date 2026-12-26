// Commands that replace the open project or its state by another one (T-169). Track and device ids may repeat there, so
// what the user began for the old one, such as a typed value, must not be sent any more.
import { createContext } from "react";

/** Causes after which the open project is another one, not only another version of the same. */
const ANOTHER_PROJECT: ReadonlySet<string> = new Set(["project.new", "project.open", "recovery.restore"]);

const REPLACING: ReadonlySet<string> = new Set([
  ...ANOTHER_PROJECT,
  // Another version of the same project: a device added after it was saved may have the id of a different one there.
  // version.setAB is counted also when it only names the pair, which the notification does not tell.
  "version.setAB",
  "version.switch",
  "version.toggleAB",
]);

/** Whether a project.changed notification with this cause reports another project or version. */
export function replacesProject(cause: string): boolean {
  return REPLACING.has(cause);
}

/** Whether it reports another project. View settings by track id end then, but not with another version (T-166). */
export function opensAnotherProject(cause: string): boolean {
  return ANOTHER_PROJECT.has(cause);
}

/** Reads how many times the project was replaced, as far as the engine has reported it (useEngineProject). */
export const ProjectReplacementContext = createContext<() => number>(() => 0);
