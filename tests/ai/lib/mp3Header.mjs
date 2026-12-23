// T-088: a tiny MP3 (MPEG audio) frame parser for the m4-versions checker, no dependencies.
//
// `parseMp3(bytes)` skips a leading ID3v2 tag, then walks the MPEG audio frames from the first frame header to
// the end of the file (a trailing 128-byte ID3v1 "TAG" is allowed) and reports what the headers say: MPEG
// version, layer, sample rate, the bit rate of every frame, the channel mode, whether the first frame is a
// Xing/Info tag frame (LAME writes "Info" for CBR files) and the duration from the number of audio frames.
// It does not decode audio. Unit-tested in mcp-server/test/aiM4Checker.test.ts.

/** Bit rates (kbit/s) of MPEG-1 Layer III by the header's 4-bit index (0 = free format, 15 = invalid). */
const MPEG1_LAYER3_KBPS = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, -1];
/** Bit rates (kbit/s) of MPEG-2/2.5 Layer III. */
const MPEG2_LAYER3_KBPS = [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, -1];
const SAMPLE_RATES = { 1: [44100, 48000, 32000], 2: [22050, 24000, 16000], 2.5: [11025, 12000, 8000] };
const VERSIONS = { 0: 2.5, 2: 2, 3: 1 }; // header bits 19-20 (1 is reserved)
const LAYERS = { 1: 3, 2: 2, 3: 1 }; // header bits 17-18 (0 is reserved)
const CHANNEL_MODES = ["stereo", "joint stereo", "dual channel", "mono"];

/** Size of a leading ID3v2 tag (10-byte header + syncsafe size + optional footer), 0 if there is none. */
function id3v2Size(bytes) {
  if (bytes.length < 10 || bytes[0] !== 0x49 || bytes[1] !== 0x44 || bytes[2] !== 0x33) return 0; // "ID3"
  const size = ((bytes[6] & 0x7f) << 21) | ((bytes[7] & 0x7f) << 14) | ((bytes[8] & 0x7f) << 7) | (bytes[9] & 0x7f);
  const footer = (bytes[5] & 0x10) !== 0 ? 10 : 0;
  return 10 + size + footer;
}

/** The frame header at `offset`, or undefined if the 4 bytes there are not a valid MPEG audio Layer III header. */
export function readFrameHeader(bytes, offset) {
  if (offset + 4 > bytes.length) return undefined;
  const header =
    ((bytes[offset] << 24) | (bytes[offset + 1] << 16) | (bytes[offset + 2] << 8) | bytes[offset + 3]) >>> 0;
  if ((header & 0xffe00000) >>> 0 !== 0xffe00000) return undefined; // 11-bit frame sync
  const version = VERSIONS[(header >>> 19) & 3];
  const layer = LAYERS[(header >>> 17) & 3];
  const bitrateIndex = (header >>> 12) & 15;
  const sampleRateIndex = (header >>> 10) & 3;
  if (version === undefined || layer !== 3 || sampleRateIndex === 3) return undefined;
  const kbps = (version === 1 ? MPEG1_LAYER3_KBPS : MPEG2_LAYER3_KBPS)[bitrateIndex];
  if (kbps <= 0) return undefined; // free format or invalid
  const sampleRate = SAMPLE_RATES[version][sampleRateIndex];
  const padding = (header >>> 9) & 1;
  const samplesPerFrame = version === 1 ? 1152 : 576;
  const length = Math.floor(((samplesPerFrame / 8) * kbps * 1000) / sampleRate) + padding;
  const channelMode = CHANNEL_MODES[(header >>> 6) & 3];
  return { version, layer, bitrateKbps: kbps, sampleRate, padding, length, samplesPerFrame, channelMode };
}

/** "Xing" or "Info" if the frame at `offset` is a Xing/Info (LAME) tag frame, else undefined. */
function tagOfFrame(bytes, offset, frame) {
  const mono = frame.channelMode === "mono";
  const sideInfo = frame.version === 1 ? (mono ? 17 : 32) : mono ? 9 : 17;
  const at = offset + 4 + sideInfo;
  const text = String.fromCharCode(...bytes.subarray(at, at + 4));
  return text === "Xing" || text === "Info" ? text : undefined;
}

/**
 * @param {Uint8Array} bytes the whole file
 * @returns {{ ok: boolean, error?: string, id3v2Bytes: number, firstFrameOffset?: number, version?: number,
 *   layer?: number, sampleRate?: number, channelMode?: string, bitratesKbps: number[], frames: number,
 *   audioFrames: number, tag?: string, durationSeconds: number, trailingBytes: number }}
 *   `bitratesKbps`: the distinct bit rates of the audio frames (one value for a CBR file); `frames` counts every frame,
 *   `audioFrames` without the Xing/Info tag frame; `trailingBytes`: bytes after the last frame that are not a
 *   frame (an ID3v1 tag is not counted). ok = at least one audio frame and the frames reach the end of the file.
 */
export function parseMp3(bytes) {
  const id3v2Bytes = id3v2Size(bytes);
  const result = {
    ok: false,
    id3v2Bytes,
    bitratesKbps: [],
    frames: 0,
    audioFrames: 0,
    durationSeconds: 0,
    trailingBytes: 0,
  };
  let offset = id3v2Bytes;
  const first = readFrameHeader(bytes, offset);
  if (!first) return { ...result, error: `no MPEG audio Layer III frame header at byte ${offset}` };
  Object.assign(result, {
    firstFrameOffset: offset,
    version: first.version,
    layer: first.layer,
    sampleRate: first.sampleRate,
    channelMode: first.channelMode,
  });
  const tag = tagOfFrame(bytes, offset, first);
  if (tag) result.tag = tag;
  const bitrates = new Set();
  let end = bytes.length;
  if (end - 128 >= offset && bytes[end - 128] === 0x54 && bytes[end - 127] === 0x41 && bytes[end - 126] === 0x47)
    end -= 128; // ID3v1 "TAG"
  while (offset < end) {
    const frame = readFrameHeader(bytes, offset);
    if (!frame || frame.sampleRate !== first.sampleRate || frame.version !== first.version) break;
    if (offset + frame.length > end) break; // truncated last frame
    if (!(tag && result.frames === 0)) bitrates.add(frame.bitrateKbps); // the tag frame carries no audio
    result.frames += 1;
    offset += frame.length;
  }
  result.bitratesKbps = [...bitrates].sort((a, b) => a - b);
  result.audioFrames = result.frames - (tag ? 1 : 0);
  result.durationSeconds = (result.audioFrames * first.samplesPerFrame) / first.sampleRate;
  result.trailingBytes = end - offset;
  if (result.audioFrames < 1) return { ...result, error: "no audio frames" };
  if (result.trailingBytes > 0)
    return { ...result, error: `${result.trailingBytes} bytes after frame ${result.frames} are not an MPEG frame` };
  return { ...result, ok: true };
}
