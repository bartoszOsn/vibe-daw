// Choosing files and folders on the engine's computer (T-033, T-034). The UI asks a picker for an absolute path
// and then sends the command with it (clip.importAudio, project.open, project.save); how the path is chosen
// depends on where the UI runs:
//  - desktop app: the operating system's file/folder dialogs through the desktop bridge `window.vibeNative`
//    (T-035, shell/vibeNative.ts),
//  - plain browser (development, Playwright): a small dialog with an absolute path field
//    (PathInputDialog), because a browser cannot reveal paths on the engine's computer.
// The engine reads and writes the files itself, so a picker only ever returns a path, never file contents.
import { getVibeNative } from "../shell/vibeNative";

export interface AudioFilePicker {
  /** Asks the user for an audio file; resolves to its absolute path, or null if cancelled. */
  pickAudioFile(): Promise<string | null>;
}

export interface ProjectFilePicker {
  /** Asks for an existing project folder to open; resolves to its absolute path, or null if cancelled. */
  pickProjectToOpen(): Promise<string | null>;
  /** Asks where to save the project (`suggestedPath`: the current folder, if any); null if cancelled. */
  pickProjectSaveLocation(suggestedPath: string | null): Promise<string | null>;
}

export interface ExportFilePicker {
  /** Asks where to write an audio export (T-085); resolves to an absolute path ending in the format's extension,
      or null if cancelled. */
  pickExportLocation(suggestedPath: string | null, format: "wav" | "mp3"): Promise<string | null>;
}

/** Every kind of path the UI asks for. */
export type FilePicker = AudioFilePicker & ProjectFilePicker;

/** File extensions clip.importAudio accepts (for native dialog filters and the path field's hint). */
export const AUDIO_FILE_EXTENSIONS = ["wav", "aif", "aiff", "flac"] as const;

/** Extension of a project folder (`<name>.vibe`; project.save and project.open require it). */
export const PROJECT_FOLDER_EXTENSION = "vibe";

/** The desktop app's native audio file dialog, or null when there is no desktop bridge (plain browser). */
export function nativeAudioFilePicker(): AudioFilePicker | null {
  const bridge = getVibeNative();
  if (bridge === null) return null;
  return { pickAudioFile: () => bridge.chooseAudioFile() };
}

/** The desktop app's native project folder dialogs, or null when there is no desktop bridge (plain browser). */
export function nativeProjectFilePicker(): ProjectFilePicker | null {
  const bridge = getVibeNative();
  if (bridge === null) return null;
  return {
    pickProjectToOpen: () => bridge.chooseProjectToOpen(),
    pickProjectSaveLocation: (suggestedPath) => bridge.chooseProjectSaveLocation(suggestedPath),
  };
}

/** True if `path` names a file clip.importAudio accepts (by extension). */
export function isAudioFilePath(path: string): boolean {
  const dot = path.lastIndexOf(".");
  if (dot < 0 || /[\\/]/.test(path.slice(dot))) return false;
  const extension = path.slice(dot + 1).toLowerCase();
  return (AUDIO_FILE_EXTENSIONS as readonly string[]).includes(extension);
}

/** The desktop app's native save dialog for audio exports (T-085), or null without a bridge that offers it (the
    export dialog then only has its path field). */
export function nativeExportFilePicker(): ExportFilePicker | null {
  const bridge = getVibeNative();
  if (bridge === null || typeof bridge.chooseExportLocation !== "function") return null;
  return {
    pickExportLocation: (suggestedPath, format) =>
      bridge.chooseExportLocation?.(suggestedPath, format) ?? Promise.resolve(null),
  };
}
