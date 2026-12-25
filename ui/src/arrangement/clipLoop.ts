// What a looped clip plays where (Clip.loop, ADR T-119-1). The content [loop.start, loop.start + loop.length)
// repeats from the clip start to its end; repeats begin at clip.start - loop.offset + k * loop.length.
import type { Clip } from "@vibe-daw/schema";

/** Beats closer than this are the same position. */
const BEAT_TOLERANCE = 1e-6;

/** Where a clip lies in the song, in beats, and what it repeats. */
export type ClipSpan = Pick<Clip, "start" | "length" | "loop">;

/**
 * The content beat (the same beats as Note.start) that a clip plays at a song beat, or null outside the clip. In a
 * looped clip it starts again at every repeat.
 */
export function contentBeatAt({ start, length, loop }: ClipSpan, songBeat: number): number | null {
  const beat = songBeat - start;
  if (beat < 0 || beat >= length) return null;
  if (loop === undefined) return beat;
  const inRepeat = (beat + loop.offset) % loop.length;
  // A rounding error before the end of a repeat is the beginning of the next one.
  return loop.start + (loop.length - inRepeat < BEAT_TOLERANCE ? 0 : inRepeat);
}

/** How often the loop fits into the clip, with at most two decimals ("5", "2.5"). Null for a clip without a loop. */
export function loopRepeats({ length, loop }: ClipSpan): string | null {
  return loop === undefined ? null : String(Math.round((length / loop.length) * 100) / 100);
}
