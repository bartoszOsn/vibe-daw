// Where two tracks hide each other, from their live spectra (T-166): the overlap of every moment (masking.ts) judged over
// about the last second, as analysis.masking judges a bar, so that gaps between notes do not count and hits do.
// The marks do not flicker: an area that is shown needs a little less than a new one, and appears and goes smoothly.
import {
  areClose,
  binAt,
  BINS,
  maskedAreas,
  maskingLevels,
  maskingOverlap,
  maskingProminence,
  MaskingReference,
  type MaskingInput,
} from "./masking";

/** The weight of a moment falls to 1/e in this time. */
const MEMORY_MS = 1000;
/** Both must have been prominent for at least this share of the time; as in analysis.masking, two frames of a bar. */
const LEAST_PRESENCE = 0.08;
/** What an area that is shown already may fall short of the limits. */
const HOLD = 0.1;
const APPEAR_MS = 150;
const DISAPPEAR_MS = 400;
/** More time than this between two steps is a pause (silence, off screen). The past fades over all of it, but the one
    moment that is known after it counts no longer than this. */
const LONGEST_STEP_MS = 50;
/** maskingLevels() averages a third of an octave, so at the end of a sound the level has fallen by half: 3 dB, and 1 dB
    for ripple. */
const SOUND_END_DB = 4;
/** Inside this distance of an edge its sound is loudest: the third of an octave of the average. */
const INSIDE_BINS = 8;
/** How far a mark may follow the sound beyond the area: an octave. */
const LONGEST_REACH_BINS = 24;

const zeros = (): number[] => new Array<number>(BINS).fill(0);

const faded = (sum: readonly number[], moment: readonly number[], kept: number, added: number): number[] =>
  sum.map((value, bin) => value * kept + (moment[bin] ?? 0) * added);

/** The bin where the sound that both have at the edge of an area ends. The area itself can end earlier, where the level
    is just too low to count: what is drawn has to cover the shared sound that can be seen. `outward`: -1 or 1. */
function endOfSound(a: readonly number[], b: readonly number[], edge: number, outward: -1 | 1): number {
  const least = [a, b].map((levels) => {
    const inside = Array.from({ length: INSIDE_BINS + 1 }, (_, i) => levels[edge - outward * i] ?? -Infinity);
    return Math.max(...inside) - SOUND_END_DB;
  });
  let end = edge;
  for (let i = 1; i <= LONGEST_REACH_BINS; i += 1) {
    const [levelA, levelB] = [a[edge + outward * i], b[edge + outward * i]];
    if (levelA === undefined || levelB === undefined || !areClose(levelA, levelB)) break;
    if (levelA < (least[0] ?? 0) || levelB < (least[1] ?? 0)) break;
    end = edge + outward * i;
  }
  return end;
}

/** One of the two tracks. */
class Side {
  input: MaskingInput = { levels: [], prominence: zeros() };
  presence = zeros();
  /** The mean power of about the last second. */
  power = zeros();
  private powerNow = zeros();
  private reference = new MaskingReference();
  private heardAt: number | null = null;

  hear(spectrum: readonly number[], now: number): void {
    const levels = maskingLevels(spectrum);
    const seconds = this.heardAt === null ? 0 : (now - this.heardAt) / 1000;
    this.heardAt = now;
    this.input = { levels, prominence: maskingProminence(levels, this.reference.update(levels, seconds)) };
    this.powerNow = levels.map((level) => 10 ** (level / 10));
  }

  fade(kept: number, added: number): void {
    this.presence = faded(this.presence, this.input.prominence, kept, added);
    this.power = faded(this.power, this.powerNow, kept, added);
  }

  get known(): boolean {
    return this.heardAt !== null;
  }
}

export class LiveMasking {
  private sides: [Side, Side] = [new Side(), new Side()];
  private overlapNow = zeros();
  private overlap = zeros();
  private shown = zeros();
  private marked: boolean[] = [];
  private steppedAt: number | null = null;

  /** A live spectrum of one of the tracks that arrived at `now` (ms). */
  hear(side: 0 | 1, spectrum: readonly number[], now: number): void {
    this.sides[side].hear(spectrum, now);
    const [a, b] = this.sides;
    if (a.known && b.known) this.overlapNow = maskingOverlap(a.input, b.input);
  }

  /** The data of this track has ended, or another one follows: what was heard says nothing any more. */
  forget(side: 0 | 1): void {
    this.sides[side] = new Side();
    this.overlapNow = zeros();
    this.overlap = zeros();
  }

  /** Moves on to `now`. Returns per frequency how much of its mark is shown, 0..1, or null if there is none. */
  step(now: number): readonly number[] | null {
    const elapsed = this.steppedAt === null ? 0 : now - this.steppedAt;
    this.steppedAt = now;
    const heardFor = Math.min(elapsed, LONGEST_STEP_MS);
    const kept = Math.exp(-elapsed / MEMORY_MS);
    const added = 1 - Math.exp(-heardFor / MEMORY_MS);
    this.overlap = faded(this.overlap, this.overlapNow, kept, added);
    for (const side of this.sides) side.fade(kept, added);

    const [a, b] = this.sides;
    const strength = this.overlap.map((overlap, bin) => {
      const presence = Math.min(a.presence[bin] ?? 0, b.presence[bin] ?? 0);
      if (presence < LEAST_PRESENCE) return 0;
      return overlap / presence + (this.marked[bin] === true ? HOLD : 0);
    });
    const areas = maskedAreas(strength).map(({ lowHz, highHz }) => ({
      first: binAt(lowHz),
      last: binAt(highHz),
    }));
    // Only the areas themselves are held, not what is drawn beyond them, or a mark could grow step by step.
    this.marked = strength.map((_, bin) => areas.some(({ first, last }) => bin >= first && bin <= last));
    const [levelsA, levelsB] = [a, b].map(({ power }) => power.map((value) => 10 * Math.log10(value)));
    const drawn = areas.map(({ first, last }) => ({
      first: endOfSound(levelsA ?? [], levelsB ?? [], first, -1),
      last: endOfSound(levelsA ?? [], levelsB ?? [], last, 1),
    }));
    let visible = false;
    this.shown = this.shown.map((shown, bin) => {
      const next = drawn.some(({ first, last }) => bin >= first && bin <= last)
        ? Math.min(1, shown + heardFor / APPEAR_MS)
        : Math.max(0, shown - elapsed / DISAPPEAR_MS);
      if (next > 0) visible = true;
      return next;
    });
    return visible ? this.shown : null;
  }
}
