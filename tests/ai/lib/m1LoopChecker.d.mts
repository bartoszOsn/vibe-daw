// Type declarations of m1LoopChecker.mjs (for the Vitest unit test in mcp-server/test/aiM1Checker.test.ts).

export interface CheckerNote {
  id?: string;
  pitch: number;
  start: number;
  length: number;
  velocity?: number;
  muted?: boolean;
}

export interface CheckerClip {
  id: string;
  trackId?: string;
  kind: "midi" | "audio";
  start: number;
  length: number;
  muted?: boolean;
  [key: string]: unknown;
}

export interface CheckerTrack {
  id: string;
  name: string;
  kind: "midi" | "audio";
  clips: CheckerClip[];
  devices: { id: string; [key: string]: unknown }[];
  [key: string]: unknown;
}

export interface CheckerProject {
  tempoBpm: number;
  timeSignature?: { numerator: number; denominator: number };
  tracks: CheckerTrack[];
  [key: string]: unknown;
}

export interface CheckerState {
  project: CheckerProject;
  /** list_notes result per MIDI clip id. */
  notes: Record<string, CheckerNote[]>;
}

export interface CheckResult {
  ok: boolean;
  checks: { name: string; ok: boolean; detail: string }[];
}

export const M1_TEMPO_BPM: number;
export const M1_BARS: number;
export const M1_BASS_PITCH_LIMIT: number;
export const M1_PROGRESSION: { name: string; pitchClasses: number[] }[];
export const C_MAJOR_SCALE: number[];
export function noteName(pitch: number): string;
export function checkM1Loop(state: CheckerState): CheckResult;
