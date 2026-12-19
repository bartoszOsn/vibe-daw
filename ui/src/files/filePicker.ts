// Choosing a file to import (T-033). The UI asks an AudioFilePicker for an absolute path and then sends
// clip.importAudio with it; how the path is chosen depends on where the UI runs:
//  - desktop app: the operating system's file dialog through the desktop bridge (T-035 implements
//    nativeAudioFilePicker; until then it returns null),
//  - plain browser (development, Playwright): a small dialog with an absolute path field
//    (PathInputDialog), because a browser cannot reveal the path of a file it opens.
// The engine reads the file itself, so the picker only ever returns a path, never file contents.

export interface AudioFilePicker {
  /** Asks the user for an audio file; resolves to its absolute path, or null if cancelled. */
  pickAudioFile(): Promise<string | null>;
}

/** File extensions clip.importAudio accepts (for native dialog filters and the path field's hint). */
export const AUDIO_FILE_EXTENSIONS = ["wav", "aif", "aiff", "flac"] as const;

/** The desktop app's native file dialog, or null when it is not available (plain browser; until T-035). */
export function nativeAudioFilePicker(): AudioFilePicker | null {
  return null;
}
