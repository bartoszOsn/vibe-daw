// The desktop bridge (T-035): `window.vibeNative`, defined by the desktop app (app/bridge/vibeNativeBridge.js,
// injected into the WebView before the UI loads). It offers the operating system's file dialogs and the paths of
// files dropped on the window. It only ever hands over paths: the UI then sends the engine command
// (clip.importAudio, project.open, project.save, export.audio) over the WebSocket JSON-RPC bridge like any other change.
// In a plain browser there is no bridge and the UI falls back to its path dialogs (files/PathInputDialog.tsx).

/** Files dropped on the window from the operating system. */
export interface NativeFileDrop {
  /** Absolute paths on the engine's computer. */
  paths: string[];
  /** Drop position in CSS pixels of the page, when the shell knows it. */
  x?: number;
  y?: number;
}

export interface VibeNativePingReply {
  pong: string;
  app: string;
  version: string;
}

export interface VibeNative {
  readonly version: number;
  /** T-221: the version of the app as it is shown, e.g. "0.1.0 (staging)", and which kind of the app this is. */
  readonly appInfo?: { readonly version: string; readonly channel: "production" | "staging" };
  /** T-221: opens the DevTools of the WebView; false if that did not work. Only in a staging app that can do it. */
  openDevTools?(): Promise<boolean>;
  /** T-157: the text on the system's clipboard, "" if there is none. Needs no permission, unlike the WebView's own way. */
  readClipboardText?(): Promise<string>;
  /** Round trip through a native function; answers with the nonce (used by the app's --smoke-test=bridge). */
  ping(nonce?: string): Promise<VibeNativePingReply>;
  /** Native "open file" dialog for audio files; the absolute path, or null if cancelled. */
  chooseAudioFile(): Promise<string | null>;
  /** Native folder dialog for a project folder (`<name>.vibe`); null if cancelled. */
  chooseProjectToOpen(): Promise<string | null>;
  /** Native save dialog; the path always ends in `.vibe`; null if cancelled. */
  chooseProjectSaveLocation(suggestedPath: string | null): Promise<string | null>;
  /** T-085: native save dialog for File > Export Audio; the path always ends in `.wav` or `.mp3` (by `format`);
      null if cancelled. Optional: the UI falls back to its path field when it is missing. */
  chooseExportLocation?(suggestedPath: string | null, format: "wav" | "mp3"): Promise<string | null>;
  /** Calls `listener` for files dropped on the window; returns a function that unsubscribes it. */
  onFilesDropped(listener: (drop: NativeFileDrop) => void): () => void;
}

declare global {
  interface Window {
    /** Defined by the desktop app; absent in a plain browser. */
    vibeNative?: VibeNative;
  }
}

/** The desktop bridge, or null in a plain browser (or if what is there does not look like the bridge). */
export function getVibeNative(): VibeNative | null {
  if (typeof window === "undefined") return null;
  const bridge: unknown = window.vibeNative;
  if (typeof bridge !== "object" || bridge === null) return null;
  const candidate = bridge as Partial<Record<keyof VibeNative, unknown>>;
  const methods: (keyof VibeNative)[] = [
    "ping",
    "chooseAudioFile",
    "chooseProjectToOpen",
    "chooseProjectSaveLocation",
    "onFilesDropped",
  ];
  return methods.every((name) => typeof candidate[name] === "function") ? (bridge as VibeNative) : null;
}
