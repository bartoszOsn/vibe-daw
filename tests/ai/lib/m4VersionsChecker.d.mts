// Type declarations of m4VersionsChecker.mjs (for the Vitest unit test in mcp-server/test/aiM4Checker.test.ts).
import type { CheckResult } from "./m1LoopChecker.mjs";
import type { M2Track } from "./m2MixChecker.mjs";
import type { Mp3Info } from "./mp3Header.mjs";
import type { ToolCall } from "./toolCalls.mjs";

export interface M4Version {
  id: string;
  name: string;
  auto: boolean;
  timestamp: string;
  parent?: string;
  note?: string;
}

export interface M4Change {
  kind: string;
  description: string;
  trackId?: string;
  target?: string;
  property?: string;
  [key: string]: unknown;
}

export interface M4Diff {
  from: string;
  to: string;
  summary: string;
  changeCount: number;
  changes: M4Change[];
  truncated: boolean;
}

export interface M4Point {
  beat: number;
  value: number;
  curve: number;
}

export interface M4Lane {
  target: string;
  name: string;
  unit: string;
  enabled: boolean;
  points: M4Point[];
}

export interface M4Mp3 extends Partial<Mp3Info> {
  path: string;
  exists: boolean;
  sizeBytes?: number;
  modified?: string;
}

export interface M4State {
  project: { tracks: M2Track[]; master?: { id: string; [key: string]: unknown }; [key: string]: unknown };
  notes?: Record<string, unknown[]>;
  parameters?: Record<string, unknown[]>;
  versions?: { versions?: M4Version[]; current?: string; error?: unknown };
  diffs?: { beforeToAfter?: M4Diff | { error: unknown }; afterToCurrent?: M4Diff | { error: unknown } };
  volumeLanes?: { trackId: string; target: string; lane: M4Lane }[];
  mp3?: M4Mp3;
  baseline?: { scenario?: string; exportPath?: string; [key: string]: unknown };
  toolCalls?: ToolCall[];
}

export const M4_MIN_RISE_DB: number;
export const M4_BITRATE_KBPS: number;
export const M4_DURATION_TOLERANCE_SECONDS: number;
export const M4_CHECK_NAMES: { versions: string; rise: string; diff: string; mp3: string };
export function laneValueAt(points: M4Point[], beat: number, side: "left" | "right"): number;
export function laneRise(
  points: M4Point[],
  range: { start: number; end: number },
): { start: number; end: number; rise: number; falls: boolean };
export function checkM4Versions(state: M4State): CheckResult;
