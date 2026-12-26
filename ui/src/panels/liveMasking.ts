// Where two tracks hide each other, from their live spectra (T-166): the overlap of every moment (masking.ts) judged over
// about the last second, as analysis.masking judges a bar, so that gaps between notes do not count and hits do.
// The marks do not flicker: an area that is shown needs a little less than a new one, and appears and goes smoothly.
import {
  BINS,
  frequencyAt,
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

const zeros = (): number[] => new Array<number>(BINS).fill(0);

/** One of the two tracks. */
class Side {
  input: MaskingInput = { levels: [], prominence: zeros() };
  presence = zeros();
  private reference = new MaskingReference();
  private heardAt: number | null = null;

  hear(spectrum: readonly number[], now: number): void {
    const levels = maskingLevels(spectrum);
    const seconds = this.heardAt === null ? 0 : (now - this.heardAt) / 1000;
    this.heardAt = now;
    this.input = { levels, prominence: maskingProminence(levels, this.reference.update(levels, seconds)) };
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
    const kept = Math.exp(-elapsed / MEMORY_MS);
    const fade = (sum: readonly number[], moment: readonly number[]): number[] =>
      sum.map((value, bin) => value * kept + (moment[bin] ?? 0) * (1 - kept));
    this.overlap = fade(this.overlap, this.overlapNow);
    for (const side of this.sides) side.presence = fade(side.presence, side.input.prominence);

    const [a, b] = this.sides;
    const strength = this.overlap.map((overlap, bin) => {
      const presence = Math.min(a.presence[bin] ?? 0, b.presence[bin] ?? 0);
      if (presence < LEAST_PRESENCE) return 0;
      return overlap / presence + (this.marked[bin] === true ? HOLD : 0);
    });
    const areas = maskedAreas(strength);
    this.marked = strength.map((_, bin) => {
      const hz = frequencyAt(bin);
      return areas.some(({ lowHz, highHz }) => hz > lowHz * 0.999 && hz < highHz * 1.001);
    });
    let visible = false;
    this.shown = this.shown.map((shown, bin) => {
      const next =
        this.marked[bin] === true
          ? Math.min(1, shown + elapsed / APPEAR_MS)
          : Math.max(0, shown - elapsed / DISAPPEAR_MS);
      if (next > 0) visible = true;
      return next;
    });
    return visible ? this.shown : null;
  }
}
