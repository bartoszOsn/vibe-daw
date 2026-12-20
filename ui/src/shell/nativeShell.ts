// One-way status messages from the UI to the desktop app (app/src/Main.cpp), which hosts the UI in a JUCE
// WebBrowserComponent with native integration enabled: JUCE injects `window.__JUCE__.backend`, whose
// emitEvent() reaches the app's listener for SHELL_EVENT_ID. In a plain browser there is no backend and these
// calls do nothing. Engine state never travels this way: commands and project state always go over the
// WebSocket JSON-RPC bridge. The app logs these messages and its --smoke-test waits for "projectLoaded".
// Each event travels as ASCII JSON text (T-096, ./asciiJson.ts), so non-ASCII text (the window title) arrives intact.
import type { ConnectionStatus } from "../engine/rpcClient";
import { toAsciiJson } from "./asciiJson";

export const SHELL_EVENT_ID = "vibeShell";

export type ShellEvent =
  | { type: "connectionStatus"; status: ConnectionStatus }
  /** The UI received a project.get response from the engine over the WebSocket bridge. */
  | { type: "projectLoaded"; trackCount: number }
  | { type: "error"; message: string }
  /** The window title (project name and unsaved-changes marker, T-034); the app shows it in its title bar. */
  | { type: "title"; title: string };

interface JuceBackend {
  emitEvent(eventId: string, payload: unknown): void;
}

declare global {
  interface Window {
    /** Injected by JUCE's WebBrowserComponent in the desktop app; absent in a plain browser. */
    __JUCE__?: { backend?: Partial<JuceBackend> };
  }
}

/** Sends `event` to the desktop app, if the UI runs inside it. Never throws. */
export function notifyShell(event: ShellEvent): void {
  if (typeof window === "undefined") return;
  const backend = window.__JUCE__?.backend;
  if (typeof backend?.emitEvent !== "function") return;
  try {
    backend.emitEvent(SHELL_EVENT_ID, toAsciiJson(event));
  } catch {
    // The shell is going away (window closing); nothing to report to.
  }
}
