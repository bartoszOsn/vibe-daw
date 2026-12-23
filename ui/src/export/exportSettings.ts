// File > Export Audio (T-085): the dialog's settings, the export.audio params built from them and the result
// text. Pure functions, unit-tested in ui/test/exportSettings.test.ts.
//
// export.audio refuses the other format's parameters (ADR-103), so the params carry only the chosen format's:
// bitDepth + dither for WAV, bitrate + title/artist for MP3.
import type {
  AudioExportBitDepth,
  AudioExportFormat,
  ExportAudioParams,
  ExportAudioResult,
  Loop,
} from "@vibe-daw/schema";

export const EXPORT_SAMPLE_RATES = [44100, 48000] as const;
export type ExportSampleRate = (typeof EXPORT_SAMPLE_RATES)[number];

export const EXPORT_BITRATES = [128, 192, 320] as const;
export type ExportBitrate = (typeof EXPORT_BITRATES)[number];

/** "song": 0 to the end of the last clip plus the effect tail; "loop": the loop range; "custom": start/end. */
export type ExportRangeKind = "song" | "loop" | "custom";

export interface ExportSettings {
  format: AudioExportFormat;
  sampleRate: ExportSampleRate;
  bitDepth: AudioExportBitDepth;
  dither: boolean;
  bitrate: ExportBitrate;
  title: string;
  artist: string;
  range: ExportRangeKind;
  /** Custom range in beats, as typed (validated by exportParams). */
  start: string;
  end: string;
  normalize: boolean;
  path: string;
}

/** The defaults of export.audio (48 kHz, 24-bit, 320 kbps, whole song, no normalize, no dither). */
export function defaultExportSettings(loop: Loop | undefined, path: string): ExportSettings {
  return {
    format: "wav",
    sampleRate: 48000,
    bitDepth: "24",
    dither: false,
    bitrate: 320,
    title: "",
    artist: "",
    range: "song",
    start: formatBeats(loop?.start ?? 0),
    end: formatBeats((loop?.start ?? 0) + (loop?.length ?? 16)),
    normalize: false,
    path,
  };
}

function formatBeats(beats: number): string {
  return String(Math.round(beats * 1000) / 1000);
}

export function exportExtension(format: AudioExportFormat): string {
  return format === "mp3" ? ".mp3" : ".wav";
}

/** Default output file: next to the project folder, named after the project ("/music/My Song.vibe" ->
    "/music/My Song.wav"); "" for a project that was never saved (the user types a path). */
export function defaultExportPath(
  projectPath: string | undefined,
  projectName: string | undefined,
  format: AudioExportFormat,
): string {
  if (projectPath === undefined || projectPath === "") return "";
  const folder = projectPath.replace(/[\\/]+$/, "");
  const cut = Math.max(folder.lastIndexOf("/"), folder.lastIndexOf("\\"));
  if (cut < 0) return "";
  // The parent folder including its separator ("/" or "\\", as in the project path).
  const parent = folder.slice(0, cut + 1);
  const base = projectName ?? folder.slice(cut + 1).replace(/\.vibe$/i, "");
  return `${parent}${base}${exportExtension(format)}`;
}

/** The path with its .wav/.mp3 extension switched to `format`'s; other paths are returned unchanged. */
export function withExportExtension(path: string, format: AudioExportFormat): string {
  const match = /\.(wav|mp3)$/i.exec(path);
  if (match === null) return path;
  return path.slice(0, match.index) + exportExtension(format);
}

/**
 * The path with `format`'s extension added when its file name has none ("Song" -> "Song.wav"), as the native save
 * dialog does; a path that already has an extension is returned unchanged (the engine checks that it matches).
 */
export function withDefaultExportExtension(path: string, format: AudioExportFormat): string {
  const name = path.slice(Math.max(path.lastIndexOf("/"), path.lastIndexOf("\\")) + 1);
  if (/\.[^.]+$/.test(name)) return path;
  return path.replace(/\.+$/, "") + exportExtension(format);
}

export type ExportParamsResult = { ok: true; params: ExportAudioParams } | { ok: false; error: string };

/** The export.audio params of `settings`, or what is wrong with them (checked before anything is sent). */
export function exportParams(settings: ExportSettings): ExportParamsResult {
  const path = settings.path.trim();
  if (path === "") return { ok: false, error: "Enter the path of the file to write." };
  if (/[\\/]$/.test(path)) return { ok: false, error: "Enter a file name after the folder." };
  const params: ExportAudioParams = {
    path: withDefaultExportExtension(path, settings.format),
    format: settings.format,
    sampleRate: settings.sampleRate,
  };
  if (settings.format === "wav") {
    params.bitDepth = settings.bitDepth;
    // Dither only applies to 16/24-bit integer files.
    if (settings.bitDepth !== "32f") params.dither = settings.dither;
  } else {
    params.bitrate = settings.bitrate;
    const title = settings.title.trim();
    const artist = settings.artist.trim();
    if (title !== "") params.title = title;
    if (artist !== "") params.artist = artist;
  }
  if (settings.range === "custom") {
    const start = Number(settings.start.trim());
    const end = Number(settings.end.trim());
    if (settings.start.trim() === "" || !Number.isFinite(start) || start < 0)
      return { ok: false, error: "The range start must be a number of beats, 0 or more." };
    if (settings.end.trim() === "" || !Number.isFinite(end) || end <= start)
      return { ok: false, error: "The range end must be a number of beats after the start." };
    params.start = start;
    params.end = end;
  } else {
    params.range = settings.range;
  }
  params.normalize = settings.normalize;
  return { ok: true, params };
}

/** "1:02.500" (minutes, seconds with milliseconds). */
export function formatDuration(seconds: number): string {
  const totalMs = Math.max(0, Math.round(seconds * 1000));
  const minutes = Math.floor(totalMs / 60000);
  const rest = (totalMs % 60000) / 1000;
  return `${String(minutes)}:${rest.toFixed(3).padStart(6, "0")}`;
}

/** "-3.2 dBFS"; "silent" for the -200 dBFS of a silent export. */
export function formatPeak(peakDb: number): string {
  if (peakDb <= -150) return "silent";
  return `${peakDb.toFixed(1)} dBFS`;
}

/** Details line of a finished export, e.g. "Length 0:12.000 · Peak -3.2 dBFS · 24-bit WAV, 48 kHz". */
export function describeExportResult(result: ExportAudioResult): string {
  const parts = [
    `Length ${formatDuration(result.lengthSamples / result.sampleRate)}`,
    `Peak ${formatPeak(result.peakDb)}`,
  ];
  const rate = `${String(result.sampleRate / 1000)} kHz`;
  if (result.format === "mp3") parts.push(`MP3 ${String(result.bitrate ?? "")} kbps, ${rate}`);
  else
    parts.push(
      `${result.bitDepth === "32f" ? "32-bit float" : `${result.bitDepth ?? ""}-bit`} WAV, ${rate}${result.dither ? ", dithered" : ""}`,
    );
  if (result.gainDb !== 0)
    parts.push(`normalized ${result.gainDb > 0 ? "+" : ""}${result.gainDb.toFixed(1)} dB`);
  if (result.tailSeconds > 0) parts.push(`tail ${result.tailSeconds.toFixed(1)} s`);
  return parts.join(" · ");
}

/** A warning about samples a plugin produced as NaN/infinity (written as silence), or null. */
export function nonFiniteWarning(result: ExportAudioResult): string | null {
  if (result.nonFiniteSamples === 0) return null;
  return `${String(result.nonFiniteSamples)} invalid samples (NaN or infinity, usually from a misbehaving plugin) were written as silence: the file has dropouts there.`;
}
