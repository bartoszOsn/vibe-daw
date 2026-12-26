// The drums of the built-in drum synth (T-169): their keys and parameters, and how long a hit is.
import type { DrumSynthDrum } from "@vibe-daw/schema";

export interface DrumDefinition {
  /** Every parameter id of the drum starts with it. */
  id: DrumSynthDrum;
  /** As in the names of its parameters. */
  name: string;
  /** MIDI key; the engine tells it with the waveform (test/drumSynthPanel.test.ts and e2e). */
  note: number;
  /** Its own parameters besides Decay, Volume and Pan, without the id in front, in two parts around Decay. */
  before: readonly string[];
  after: readonly string[];
}

const HAT = { before: ["Tune"], after: ["Tone", "Metal"] };
const TOM = { before: ["Tune", "Sweep"], after: ["Attack"] };

/** In the order of the engine's parameters. */
export const DRUMS: readonly DrumDefinition[] = [
  {
    id: "kick",
    name: "Kick",
    note: 36,
    before: ["Tune", "Sweep", "PitchDecay"],
    after: ["Attack", "Drive"],
  },
  {
    id: "snare",
    name: "Snare",
    note: 38,
    before: ["Tune", "ToneDecay", "Noise"],
    after: ["Brightness"],
  },
  { id: "clap", name: "Clap", note: 39, before: ["Tone", "Spread"], after: [] },
  { id: "closedHat", name: "Closed Hat", note: 42, ...HAT },
  { id: "openHat", name: "Open Hat", note: 46, ...HAT },
  { id: "lowTom", name: "Low Tom", note: 45, ...TOM },
  { id: "highTom", name: "High Tom", note: 50, ...TOM },
  { id: "cymbal", name: "Cymbal", note: 49, ...HAT },
];

export const parameterIdsOf = ({ id, before, after }: DrumDefinition): string[] =>
  [...before, "Decay", ...after, "Volume", "Pan"].map((name) => id + name);

/** Bursts of a clap before the one that Decay belongs to, one Spread apart. */
const SHORT_CLAPS = 3;

/** When the sound that Decay belongs to starts (ms); its end, 60 dB down, is Decay later. */
export const decayStart = (drum: DrumSynthDrum, valueOf: (parameterId: string) => number): number =>
  drum === "clap" ? SHORT_CLAPS * valueOf("clapSpread") : 0;

/** The length of a hit in ms, for the time axis: at once, before the engine has sent the new waveform. */
export function hitLength(
  drum: DrumSynthDrum,
  decay: number,
  valueOf: (parameterId: string) => number,
): number {
  const end = decayStart(drum, valueOf) + decay;
  return drum === "snare" ? Math.max(end, valueOf("snareToneDecay")) : end;
}

/** Hats and cymbal are about 6 to 10 dB below the other drums. */
const QUIET_DRUMS: readonly DrumSynthDrum[] = ["closedHat", "openHat", "cymbal"];

/** The top of the drawing's scale, as a sample: -6 dB, for the quiet drums -12 dB, and more in steps of 6 dB for a drum that
    needs it. It never gets smaller for a quiet sound, so that turning the volume down shows. */
export function waveformTop(drum: DrumSynthDrum, peak: number): number {
  let top = QUIET_DRUMS.includes(drum) ? 0.25 : 0.5;
  while (top < peak) top *= 2;
  return top;
}

/**
 * SVG path around a waveform: along the highest samples and back along the lowest. `toX` and `toY` give px for ms and
 * samples.
 */
export function waveformPath(
  { min, max, lengthMs }: { min: readonly number[]; max: readonly number[]; lengthMs: number },
  toX: (ms: number) => number,
  toY: (sample: number) => number,
): string {
  const at = (index: number, sample: number): string =>
    `${toX(((index + 0.5) * lengthMs) / max.length).toFixed(2)} ${toY(sample).toFixed(2)}`;
  const upper = max.map((sample, index) => at(index, sample));
  const lower = min.map((sample, index) => at(index, sample)).reverse();
  return upper.length === 0 ? "" : `M${[...upper, ...lower].join("L")}Z`;
}
