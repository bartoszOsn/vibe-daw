// Type declarations of m3ListenChecker.mjs (for the Vitest unit test in mcp-server/test/aiM3Checker.test.ts).
import type { CheckResult } from "./m1LoopChecker.mjs";
import type { M2Track } from "./m2MixChecker.mjs";
import type { ToolCall } from "./toolCalls.mjs";

/** m3ListenProject.mjs summarizeAnalysis / measureTracks: one track measured alone. */
export interface M3Measurement {
  name: string;
  integratedLufs: number;
  truePeakDb: number;
  /** powerDb per spectral band name (sub, bass, lowMid, mid, upperMid, presence, air). */
  bandsDb: Record<string, number>;
}

export interface M3State {
  project: { tracks: M2Track[]; [key: string]: unknown };
  notes?: Record<string, unknown[]>;
  parameters?: Record<string, unknown[]>;
  /** Measurement per track id after the run. */
  analysis?: Record<string, M3Measurement>;
  /** Measurement of the unchanged prepared project. */
  baseline?: { scenario?: string; range?: { start: number; end: number }; tracks: Record<string, M3Measurement> };
  /** The agent's tool calls; undefined when no transcript was given. */
  toolCalls?: ToolCall[];
}

export const M3_OFFENDING_TRACK_NAME: string;
export const M3_ANALYSIS_TOOLS: string[];
export const M3_MIN_LEVEL_DROP_DB: number;
export const M3_MIN_LOW_MID_DROP_DB: number;
export const M3_MIN_AUDIBLE_LUFS: number;
export function checkM3Listen(state: M3State): CheckResult;
