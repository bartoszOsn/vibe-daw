// Choosing files and folders on the engine's computer (T-033, T-034). The UI asks a picker for an absolute path
// and then sends the command with it (clip.importAudio, project.open, project.save); how the path is chosen
// depends on where the UI runs:
//  - desktop app: the operating system's file/folder dialogs through the desktop bridge (T-035 implements
//    nativeAudioFilePicker and nativeProjectFilePicker; until then they return null),
//  - plain browser (development, Playwright): a small dialog with an absolute path field
//    (PathInputDialog), because a browser cannot reveal paths on the engine's computer.
// The engine reads and writes the files itself, so a picker only ever returns a path, never file contents.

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

/** Every kind of path the UI asks for. */
export type FilePicker = AudioFilePicker & ProjectFilePicker;

/** File extensions clip.importAudio accepts (for native dialog filters and the path field's hint). */
export const AUDIO_FILE_EXTENSIONS = ["wav", "aif", "aiff", "flac"] as const;

/** Extension of a project folder (`<name>.vibe`; project.save and project.open require it). */
export const PROJECT_FOLDER_EXTENSION = "vibe";

/** The desktop app's native file dialog, or null when it is not available (plain browser; until T-035). */
export function nativeAudioFilePicker(): AudioFilePicker | null {
  return null;
}

/** The desktop app's native project folder dialogs, or null when not available (plain browser; until T-035). */
export function nativeProjectFilePicker(): ProjectFilePicker | null {
  return null;
}
