// Type declarations of mp3Header.mjs (for the Vitest unit test in mcp-server/test/aiM4Checker.test.ts).
export interface Mp3FrameHeader {
  version: number;
  layer: number;
  bitrateKbps: number;
  sampleRate: number;
  padding: number;
  length: number;
  samplesPerFrame: number;
  channelMode: string;
}

export interface Mp3Info {
  ok: boolean;
  error?: string;
  id3v2Bytes: number;
  firstFrameOffset?: number;
  version?: number;
  layer?: number;
  sampleRate?: number;
  channelMode?: string;
  bitratesKbps: number[];
  frames: number;
  audioFrames: number;
  tag?: string;
  durationSeconds: number;
  trailingBytes: number;
}

export function readFrameHeader(bytes: Uint8Array, offset: number): Mp3FrameHeader | undefined;
export function parseMp3(bytes: Uint8Array): Mp3Info;
