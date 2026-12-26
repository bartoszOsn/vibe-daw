// Where two tracks hide each other right now (T-150), for the EQ graph (T-166). The same calculation as analysis.masking
// makes for a part of the song, so the panel and the agent agree: engine/include/vibe/analysis/Masking.h explains it and
// has the reasons. tests/fixtures/masking-table.json, written by the engine's tests, keeps both the same.
//
// Use: `live.watch` both tracks by trackId (their sound behind the fader) and keep one MaskingReference per track. For
// every live.data message take the output spectrum: levels = maskingLevels (spectrum), then prominence =
// maskingProminence (levels, reference.update (levels, seconds since the last message)). maskingOverlap() of both is the
// overlap of this moment. LiveMasking (liveMasking.ts) does this and judges the last second, as analysis.masking judges a
// bar.

const FULL_OVERLAP_DB = 3;
const NO_OVERLAP_DB = 12;
const FULL_PROMINENCE_DB = -6;
const NO_PROMINENCE_DB = -18;
const TILT_DB_PER_OCTAVE = 3;
const REFERENCE_FALL_DB_PER_SECOND = 3;
const QUIETEST_REFERENCE_DB = -60;
const AREA_OVERLAP = 0.5;
const EDGE_OVERLAP = 0.35;
const LARGEST_GAP_BINS = 3;
const SMALLEST_AREA_BINS = 8;
const SMALLEST_CORE_BINS = 4;
const HALF_BAND_BINS = 4;
const FLOOR_DB = -160;

/** Frequencies of a live spectrum. */
export const BINS = 240;
const LOWEST_HZ = 20;
const OCTAVES_PER_BIN = Math.log2(20_000 / LOWEST_HZ) / (BINS - 1);

/** The frequency of a bin in Hz; also between two bins, for the edge of one. */
export const frequencyAt = (bin: number): number => LOWEST_HZ * 2 ** (bin * OCTAVES_PER_BIN);
/** The bin of a frequency that frequencyAt() returned. */
export const binAt = (hz: number): number => Math.round(Math.log2(hz / LOWEST_HZ) / OCTAVES_PER_BIN);
/** Music gets quieter towards high frequencies; this makes up for it. 0 dB at 1 kHz. */
const tiltAt = (bin: number): number => TILT_DB_PER_OCTAVE * Math.log2(frequencyAt(bin) / 1000);

/** The mean power within a third of an octave around every frequency of a live spectrum (240 values in dB). */
export function maskingLevels(spectrum: readonly number[]): number[] {
  const powers = spectrum.map((level) => 10 ** (level / 10));
  return powers.map((_, bin) => {
    const band = powers.slice(Math.max(0, bin - HALF_BAND_BINS), bin + HALF_BAND_BINS + 1);
    const sum = band.reduce((total, power) => total + power, 0);
    return Math.max(FLOOR_DB, 10 * Math.log10(sum / (2 * HALF_BAND_BINS + 1)));
  });
}

/** The highest recent level of a track: follows a louder sound at once and falls slowly. */
export class MaskingReference {
  private reference = FLOOR_DB;

  update(levels: readonly number[], seconds: number): number {
    const fallen = this.reference - REFERENCE_FALL_DB_PER_SECOND * seconds;
    this.reference = Math.max(FLOOR_DB, fallen, ...levels.map((level, bin) => level + tiltAt(bin)));
    return this.reference;
  }
}

/** 0..1 per frequency: how important this part of the spectrum is for the sound of the track. */
export function maskingProminence(levels: readonly number[], reference: number): number[] {
  return levels.map((level, bin) => {
    if (reference < QUIETEST_REFERENCE_DB) return 0;
    const share =
      (level + tiltAt(bin) - reference - NO_PROMINENCE_DB) / (FULL_PROMINENCE_DB - NO_PROMINENCE_DB);
    return Math.min(1, Math.max(0, share));
  });
}

export interface MaskingInput {
  levels: readonly number[];
  prominence: readonly number[];
}

/** 0..1: 1 = equally loud, 0 = one clearly leads. */
const closenessOf = (levelA: number, levelB: number): number =>
  Math.min(1, Math.max(0, (NO_OVERLAP_DB - Math.abs(levelA - levelB)) / (NO_OVERLAP_DB - FULL_OVERLAP_DB)));

/** Whether two levels are as close as they have to be at the edge of an area. */
export const areClose = (levelA: number, levelB: number): boolean =>
  closenessOf(levelA, levelB) >= EDGE_OVERLAP;

/** 0..1 per frequency: 1 = both are important there and equally loud, 0 = one clearly leads or only one is there. */
export function maskingOverlap(a: MaskingInput, b: MaskingInput): number[] {
  return a.levels.map((level, bin) => {
    const closeness = closenessOf(level, b.levels[bin] ?? FLOOR_DB);
    return closeness * Math.min(a.prominence[bin] ?? 0, b.prominence[bin] ?? 0);
  });
}

export interface MaskedArea {
  lowHz: number;
  highHz: number;
}

/** The bands in which the two hide each other: at least a third of an octave wide, with an overlap of
    0.5 inside and 0.35 at the edges. */
export function maskedAreas(overlap: readonly number[]): MaskedArea[] {
  const areas: { first: number; last: number }[] = [];
  overlap.forEach((value, bin) => {
    if (value < EDGE_OVERLAP) return;
    const open = areas.at(-1);
    if (open !== undefined && bin - open.last <= LARGEST_GAP_BINS + 1) open.last = bin;
    else areas.push({ first: bin, last: bin });
  });
  return areas
    .filter(({ first, last }) => {
      const core = overlap.slice(first, last + 1).filter((value) => value >= AREA_OVERLAP).length;
      return last - first + 1 >= SMALLEST_AREA_BINS && core >= SMALLEST_CORE_BINS;
    })
    .map(({ first, last }) => {
      const middle = Math.floor((first + last) / 2);
      // Without the half third of an octave that maskingLevels() adds on both sides.
      return {
        lowHz: frequencyAt(Math.min(first + HALF_BAND_BINS, middle - 1)),
        highHz: frequencyAt(Math.max(last - HALF_BAND_BINS, middle + 1)),
      };
    });
}
