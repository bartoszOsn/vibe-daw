// File and Edit commands of the app (T-034): New, Open…, Save, Save As…, Undo, Redo, their keyboard shortcuts
// and the window title. Everything goes through engine commands (project.*, edit.undo/redo); the project state
// shown afterwards arrives through project.changed like any other change.
import type { EditGetHistoryResult, Project } from "@vibe-daw/schema";
import { useEffect, useMemo, useRef } from "react";
import type { UnsavedChoice } from "../files/UnsavedChangesDialog";
import type { ProjectFilePicker } from "../files/filePicker";
import type { EngineClient } from "../engine/rpcClient";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import { notifyShell } from "../shell/nativeShell";

/** Name of a project that has never been saved. */
export const UNTITLED_PROJECT = "Untitled";

export const APP_NAME = "Vibe DAW";

/** Window title: "• My Song — Vibe DAW" while there are unsaved changes, "My Song — Vibe DAW" otherwise. */
export function windowTitle(project: Project | null): string {
  if (project === null) return APP_NAME;
  return `${project.dirty ? "• " : ""}${project.name ?? UNTITLED_PROJECT} — ${APP_NAME}`;
}

/** True on macOS, where shortcuts use Cmd instead of Ctrl. */
export function isMacPlatform(): boolean {
  if (typeof navigator === "undefined") return false;
  return /Mac|iPhone|iPad/.test(navigator.platform || navigator.userAgent);
}

/** Shortcut hint for menus: "Ctrl+Z" or "Cmd+Z". */
export function shortcutLabel(keys: string): string {
  return `${isMacPlatform() ? "Cmd" : "Ctrl"}+${keys}`;
}

export type ProjectCommand = "new" | "open" | "save" | "saveAs" | "undo" | "redo";

/** Maps a key press to a File/Edit command: Ctrl+Z undo, Ctrl+Shift+Z and Ctrl+Y redo, Ctrl+N/O/S, Ctrl+Shift+S
    (Cmd instead of Ctrl on macOS; either modifier is accepted, as for the other app shortcuts). */
export function commandForKey(event: KeyboardEvent): ProjectCommand | null {
  if (!(event.ctrlKey || event.metaKey) || event.altKey) return null;
  const key = event.key.toLowerCase();
  if (key === "z") return event.shiftKey ? "redo" : "undo";
  if (key === "y" && !event.shiftKey) return "redo";
  if (key === "s") return event.shiftKey ? "saveAs" : "save";
  if (event.shiftKey) return null;
  if (key === "n") return "new";
  if (key === "o") return "open";
  return null;
}

/** Outcome of the unsaved-changes check before the open project is replaced (New, Open, recovery). */
export interface ReplaceDecision {
  /** False: the user cancelled (or saving failed); keep the open project. */
  proceed: boolean;
  /** True if the user chose to discard unsaved changes (e.g. recovery.restore's discardCurrent). */
  discardCurrent: boolean;
}

export interface ProjectCommands {
  run(command: ProjectCommand): void;
  /** The check New and Open run first: if the open project has unsaved changes, asks Save / Discard / Cancel. */
  confirmReplace(): Promise<ReplaceDecision>;
  /** What undo/redo would do now (for the Edit menu labels); null if it could not be read. */
  history(): Promise<EditGetHistoryResult | null>;
}

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

export function useProjectCommands({
  client,
  project,
  canEdit,
  picker,
  confirmUnsaved,
  onError,
}: {
  client: EngineClient;
  project: Project | null;
  canEdit: boolean;
  picker: ProjectFilePicker;
  confirmUnsaved: (name: string) => Promise<UnsavedChoice>;
  /** Reports a failed command (null clears the last error). */
  onError: (message: string | null) => void;
}): ProjectCommands {
  // Latest values for the stable callbacks below (updated after every render).
  const latest = useRef({ client, project, canEdit, picker, confirmUnsaved, onError });
  useEffect(() => {
    latest.current = { client, project, canEdit, picker, confirmUnsaved, onError };
  });

  const commands = useMemo<ProjectCommands>(() => {
    /** Runs `action`, reporting a failure as "<label>: <reason>". Resolves to false on failure. */
    const attempt = async (label: string, action: () => Promise<unknown>): Promise<boolean> => {
      latest.current.onError(null);
      try {
        await action();
        return true;
      } catch (reason: unknown) {
        latest.current.onError(`${label}: ${errorText(reason)}`);
        return false;
      }
    };

    const saveAs = async (): Promise<boolean> => {
      const { client: engine, project: current, picker: files } = latest.current;
      const path = await files.pickProjectSaveLocation(current?.path ?? null);
      if (path === null) return false;
      return attempt("Could not save project", () => engine.call("project.save", { path }));
    };

    const save = async (): Promise<boolean> => {
      const { client: engine, project: current } = latest.current;
      if (current?.path === undefined) return saveAs();
      return attempt("Could not save project", () => engine.call("project.save", {}));
    };

    /** The open project as the engine has it now (null = none); the cached state if it cannot be read. */
    const currentProject = async (): Promise<Project | null> => {
      const { client: engine, project: cached } = latest.current;
      try {
        return await engine.call("project.get", {});
      } catch {
        // No project open (no_project) or the request failed: fall back to what the UI knows.
        return cached;
      }
    };

    /** Before New/Open/recovery: asks what to do with unsaved changes. */
    const confirmReplace = async (): Promise<ReplaceDecision> => {
      // Ask the engine, not the cached state: an agent's change may not have arrived as project.changed yet.
      const current = await currentProject();
      if (current === null || !current.dirty) return { proceed: true, discardCurrent: false };
      const choice = await latest.current.confirmUnsaved(current.name ?? UNTITLED_PROJECT);
      if (choice === "cancel") return { proceed: false, discardCurrent: false };
      if (choice === "discard") return { proceed: true, discardCurrent: true };
      return { proceed: await save(), discardCurrent: false };
    };

    /** True if the project may be replaced. */
    const mayReplace = async (): Promise<boolean> => (await confirmReplace()).proceed;

    const runAsync = async (command: ProjectCommand): Promise<void> => {
      const { client: engine } = latest.current;
      switch (command) {
        case "undo":
          await attempt("Could not undo", () => engine.call("edit.undo", {}));
          return;
        case "redo":
          await attempt("Could not redo", () => engine.call("edit.redo", {}));
          return;
        case "save":
          await save();
          return;
        case "saveAs":
          await saveAs();
          return;
        case "new":
          if (await mayReplace())
            await attempt("Could not create project", () => engine.call("project.new", {}));
          return;
        case "open": {
          if (!(await mayReplace())) return;
          const path = await latest.current.picker.pickProjectToOpen();
          if (path === null) return;
          await attempt("Could not open project", () => latest.current.client.call("project.open", { path }));
          return;
        }
      }
    };

    return {
      run: (command) => {
        // New and Open work without a project; everything else needs one.
        const { client: engine, canEdit: editable } = latest.current;
        const needsProject = command !== "new" && command !== "open";
        if (engine.connectionStatus !== "open" || (needsProject && !editable)) return;
        void runAsync(command);
      },
      confirmReplace,
      history: async () => {
        try {
          return await latest.current.client.call("edit.getHistory", {});
        } catch {
          return null;
        }
      },
    };
  }, []);

  // Shortcuts work anywhere except in text fields (which keep their native undo) and when another handler
  // (e.g. the piano roll's own note editing) already handled the key.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent): void => {
      if (event.defaultPrevented || isEditableTarget(event.target)) return;
      const command = commandForKey(event);
      if (command === null) return;
      // Ctrl+S, Ctrl+O ... are browser shortcuts too; keep them in the app.
      event.preventDefault();
      // Holding Ctrl+Z repeats undo, as in Ableton; file commands only once per press.
      if (event.repeat && command !== "undo" && command !== "redo") return;
      commands.run(command);
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [commands]);

  // Window title: page title in the browser, title bar in the desktop app.
  const title = windowTitle(project);
  useEffect(() => {
    document.title = title;
    notifyShell({ type: "title", title });
  }, [title]);

  return commands;
}
