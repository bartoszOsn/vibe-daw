// Pure helpers for audio clips in the arrangement (T-033): the clip.getPeaks resolution for a zoom level,
// the SVG path of a waveform, and the geometry of the gain and fade handles.
import type { PeakChannel } from "@vibe-daw/schema";

/** clip.getPeaks limits (ADR-043): pointsPerBeat in (0, 1024], at most 65536 points per call. */
export const MAX_POINTS_PER_BEAT = 1024;
export const MAX_PEAK_POINTS = 65536;
/** Lowest resolution asked for, so the loop below ends even for absurdly long clips. */
const MIN_POINTS_PER_BEAT = 2 ** -16;

/** clip.setGain range in dB. */
export const GAIN_MIN_DB = -70;
export const GAIN_MAX_DB = 24;

/**
 * Peaks resolution for a clip at a zoom level: at least one point per CSS pixel, rounded up to a power of
 * two so small zoom steps reuse the same peaks (and the cache), at most 1024 per beat, and lowered until
 * the whole clip fits in one call (65536 points).
 */
export function peaksPointsPerBeat(pixelsPerBeat: number, lengthBeats: number): number {
  let ppb = Math.min(
    MAX_POINTS_PER_BEAT,
    2 ** Math.ceil(Math.log2(Math.max(pixelsPerBeat, MIN_POINTS_PER_BEAT))),
  );
  while (ppb > MIN_POINTS_PER_BEAT && Math.ceil(lengthBeats * ppb) > MAX_PEAK_POINTS) ppb /= 2;
  return ppb;
}

const clampUnit = (value: number): number => Math.max(-1, Math.min(1, value));
const fmt = (value: number): string => String(Math.round(value * 1000) / 1000);

/**
 * Closed SVG path of one channel's envelope in a coordinate system where bucket i spans x in [i, i + 1)
 * and the channel's band is y in [band, band + 1] (sample value +1 at the top, -1 at the bottom):
 * the maxima from left to right, then the minima back. Values beyond +-1 (positive clip gain) are clipped.
 */
export function waveformPath(channel: PeakChannel, band: number): string {
  const count = Math.min(channel.min.length, channel.max.length);
  if (count === 0) return "";
  const centre = band + 0.5;
  const y = (value: number): string => fmt(centre - clampUnit(value) / 2);
  const parts: string[] = [];
  for (let i = 0; i < count; i++)
    parts.push(`${i === 0 ? "M" : "L"}${String(i + 0.5)} ${y(channel.max[i] ?? 0)}`);
  for (let i = count - 1; i >= 0; i--) parts.push(`L${String(i + 0.5)} ${y(channel.min[i] ?? 0)}`);
  parts.push("Z");
  return parts.join("");
}

/** `peaks` without the points after the first `count`. */
export function firstPoints<T extends { points: number; channels: readonly PeakChannel[] }>(
  peaks: T,
  count: number,
): T {
  if (peaks.points <= count) return peaks;
  const channels = peaks.channels.map(({ min, max }) => ({
    min: min.slice(0, count),
    max: max.slice(0, count),
  }));
  return { ...peaks, points: count, channels };
}

/** `peaks` as two equal points per channel: the lowest and highest value of all points. */
export function levelOnly<T extends { points: number; channels: readonly PeakChannel[] }>(peaks: T): T {
  const channels = peaks.channels.map((channel) => {
    const min = channel.min.reduce((low, value) => Math.min(low, value), 0);
    const max = channel.max.reduce((high, value) => Math.max(high, value), 0);
    return { min: [min, min], max: [max, max] };
  });
  return { ...peaks, points: 2, channels };
}

/** Largest absolute sample value in the peaks (0 = silence or nothing drawn). */
export function peakAmplitude(channels: readonly PeakChannel[]): number {
  let peak = 0;
  for (const channel of channels) {
    for (const value of channel.max) peak = Math.max(peak, Math.abs(value));
    for (const value of channel.min) peak = Math.max(peak, Math.abs(value));
  }
  return peak;
}

/**
 * Vertical position of the gain line as a fraction of the clip body (0 = top = +24 dB, 1 = bottom = -70 dB).
 * Linear in dB; 0 dB sits a quarter of the way down, as in Ableton's clip volume line.
 */
export function gainLineFraction(gainDb: number): number {
  const clamped = Math.max(GAIN_MIN_DB, Math.min(GAIN_MAX_DB, gainDb));
  return (GAIN_MAX_DB - clamped) / (GAIN_MAX_DB - GAIN_MIN_DB);
}

/** Gain after a vertical drag of `deltaY` px (down = quieter), rounded to 0.1 dB and clamped. */
export function draggedGain(startDb: number, deltaY: number, dbPerPixel: number): number {
  const value = Math.round((startDb - deltaY * dbPerPixel) * 10) / 10;
  return Math.max(GAIN_MIN_DB, Math.min(GAIN_MAX_DB, value));
}

/** Fade length after a horizontal drag, kept within 0..(clip length - the other fade). */
export function clampFade(value: number, lengthBeats: number, otherFade: number): number {
  return Math.max(0, Math.min(Math.max(0, lengthBeats - otherFade), value));
}

/** Display text of a gain, e.g. "+3.0 dB", "-6.5 dB", "0.0 dB". */
export function formatGain(gainDb: number): string {
  const text = gainDb.toFixed(1);
  return `${gainDb > 0 ? "+" : ""}${text === "-0.0" ? "0.0" : text} dB`;
}
