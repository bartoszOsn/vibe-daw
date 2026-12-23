// Type declarations of m4VersionsProject.mjs (for the Vitest tests in mcp-server/test/).
import type { M4Mp3, M4Version } from "./m4VersionsChecker.mjs";

export const M4_VERSIONS_PROJECT: {
  tempoBpm: number;
  beatsPerBar: number;
  verse: { name: string; start: number; end: number };
  chorus: { name: string; start: number; end: number };
  tracks: Record<string, { name: string; instrument: string; volumeDb: number }>;
  versionNames: { before: string; after: string };
  exportPath: string[];
  exportBitrateKbps: number;
  projectFolder: string;
  baselineFile: string;
};
export const M4_RISE_RANGE: { start: number; end: number };
export const M4_SONG_SECONDS: number;
export function findVersion(versions: M4Version[] | undefined, name: string): M4Version | undefined;
export function readMp3(path: string): M4Mp3;
