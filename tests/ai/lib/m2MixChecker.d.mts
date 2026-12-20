// Type declarations of m2MixChecker.mjs (for the Vitest unit test in mcp-server/test/aiM2Checker.test.ts).
import type { CheckResult } from "./m1LoopChecker.mjs";

export interface M2Device {
  id: string;
  pluginId: string;
  name: string;
  kind?: string;
  bypassed?: boolean;
  [key: string]: unknown;
}

export interface M2Send {
  returnTrackId: string;
  levelDb: number;
  preFader?: boolean;
}

export interface M2Track {
  id: string;
  name: string;
  kind: "midi" | "audio" | "return";
  volumeDb: number;
  pan: number;
  muted?: boolean;
  devices: M2Device[];
  sends: M2Send[];
  [key: string]: unknown;
}

export interface M2Parameter {
  id: string;
  name?: string;
  normalized?: number;
  value?: number;
  [key: string]: unknown;
}

export interface M2State {
  project: { tracks: M2Track[]; [key: string]: unknown };
  notes?: Record<string, unknown[]>;
  /** list_parameters_device result per device id. */
  parameters?: Record<string, M2Parameter[]>;
}

export const M2_INITIAL_CHORD_VOLUME_DB: number;
export const M2_CHORD_TRACK_NAME: string;
export const M2_PAN_RANGE: { min: number; max: number };
export const MINUS_INF_DB: number;
export const M2_LOW_SHELF_MAX_GAIN_DB: number;
export const M2_LOW_SHELF_MAX_FREQ_HZ: number;
export function checkM2Mix(state: M2State): CheckResult;
