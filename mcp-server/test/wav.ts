// WAV helpers for the MCP scenario tests (T-036, T-057): write deterministic 16-bit PCM test files and read
// rendered files back with peak and RMS per channel.
import { readFileSync } from "node:fs";

/** 16-bit PCM WAV from per-channel sample functions (values -1..1, clipped), so the content is deterministic. */
export function pcm16Wav(frames: number, sampleRate: number, channels: ((frame: number) => number)[]): Buffer {
  const count = channels.length;
  const dataBytes = frames * count * 2;
  const wav = Buffer.alloc(44 + dataBytes);
  wav.write("RIFF", 0, "ascii");
  wav.writeUInt32LE(36 + dataBytes, 4);
  wav.write("WAVE", 8, "ascii");
  wav.write("fmt ", 12, "ascii");
  wav.writeUInt32LE(16, 16);
  wav.writeUInt16LE(1, 20); // PCM
  wav.writeUInt16LE(count, 22);
  wav.writeUInt32LE(sampleRate, 24);
  wav.writeUInt32LE(sampleRate * count * 2, 28);
  wav.writeUInt16LE(count * 2, 32);
  wav.writeUInt16LE(16, 34);
  wav.write("data", 36, "ascii");
  wav.writeUInt32LE(dataBytes, 40);
  for (let i = 0; i < frames; ++i)
    channels.forEach((sample, c) => {
      const value = Math.round(Math.max(-1, Math.min(1, sample(i))) * 32767);
      wav.writeInt16LE(value, 44 + (i * count + c) * 2);
    });
  return wav;
}

export interface ChannelLevels {
  /** Highest absolute sample value (linear). */
  peak: number;
  /** Root mean square over the whole file (linear). */
  rms: number;
}

export interface WavInfo {
  formatTag: number;
  channels: number;
  sampleRate: number;
  bitsPerSample: number;
  frames: number;
  /** Highest absolute sample value of all channels (linear). */
  peak: number;
  /** Peak and RMS of each channel. */
  levels: ChannelLevels[];
}

/** Reads a RIFF/WAVE file (PCM 16/24/32 or IEEE float 32, WAVE_FORMAT_EXTENSIBLE included). */
export function readWav(path: string): WavInfo {
  const file = readFileSync(path);
  if (file.toString("ascii", 0, 4) !== "RIFF" || file.toString("ascii", 8, 12) !== "WAVE")
    throw new Error(`${path} is not a RIFF/WAVE file`);
  let fmt: Omit<WavInfo, "frames" | "peak" | "levels"> | undefined;
  let data: Buffer | undefined;
  for (let offset = 12; offset + 8 <= file.length;) {
    const id = file.toString("ascii", offset, offset + 4);
    const size = file.readUInt32LE(offset + 4);
    const body = file.subarray(offset + 8, offset + 8 + size);
    if (id === "fmt ") {
      let formatTag = body.readUInt16LE(0);
      // WAVE_FORMAT_EXTENSIBLE: the real format is the first two bytes of the sub-format GUID.
      if (formatTag === 0xfffe) formatTag = body.readUInt16LE(24);
      fmt = {
        formatTag,
        channels: body.readUInt16LE(2),
        sampleRate: body.readUInt32LE(4),
        bitsPerSample: body.readUInt16LE(14),
      };
    } else if (id === "data") {
      data = body;
    }
    offset += 8 + size + (size % 2); // chunks are padded to an even size
  }
  if (!fmt || !data) throw new Error(`${path} has no fmt or data chunk`);
  const bytesPerSample = fmt.bitsPerSample / 8;
  const samples = Math.floor(data.length / bytesPerSample);
  const frames = Math.floor(samples / fmt.channels);
  const peaks = new Array<number>(fmt.channels).fill(0);
  const squares = new Array<number>(fmt.channels).fill(0);
  for (let i = 0; i < frames * fmt.channels; ++i) {
    const at = i * bytesPerSample;
    let value: number;
    if (fmt.formatTag === 3 && fmt.bitsPerSample === 32) value = data.readFloatLE(at);
    else if (fmt.formatTag === 1 && fmt.bitsPerSample === 16) value = data.readInt16LE(at) / 32768;
    else if (fmt.formatTag === 1 && fmt.bitsPerSample === 24) value = data.readIntLE(at, 3) / 8388608;
    else if (fmt.formatTag === 1 && fmt.bitsPerSample === 32) value = data.readInt32LE(at) / 2147483648;
    else throw new Error(`unsupported WAV format ${fmt.formatTag}/${fmt.bitsPerSample} bit`);
    const channel = i % fmt.channels;
    peaks[channel] = Math.max(peaks[channel] ?? 0, Math.abs(value));
    squares[channel] = (squares[channel] ?? 0) + value * value;
  }
  const levels = peaks.map((peak, c) => ({ peak, rms: frames > 0 ? Math.sqrt((squares[c] ?? 0) / frames) : 0 }));
  return { ...fmt, frames, peak: Math.max(0, ...peaks), levels };
}

/** Linear amplitude in dBFS, floored at -200 (as project.render's peakDb). */
export function toDb(linear: number): number {
  return linear > 0 ? Math.max(-200, 20 * Math.log10(linear)) : -200;
}
