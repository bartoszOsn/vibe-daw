// The envelopes of the built-in instruments (T-167): straight lines from 0 to 1 in the attack, on to the sustain level in
// the decay, and from the level at the note's end to 0 in the release, each in its set time (engine:
// audio::BuiltinSynthPlugin::Envelope). Proved against the engine in tests/unit/PanelCurveTests.cpp with
// test/synthPanel.test.ts.
//
// Times from 1 ms to 10 s do not fit one time axis. So in the graph every stage has a width of its own that grows with
// the logarithm of its time, and time runs evenly within a stage: the lines stay straight, as they are.

export interface EnvelopeSettings {
  /** ms. */
  attack: number;
  decay: number;
  /** 0..1. */
  sustain: number;
  /** ms. */
  release: number;
}

/** Level 0..1 at `ms` after the start of a note that ends at `noteOffMs`. */
export function envelopeLevel(envelope: EnvelopeSettings, noteOffMs: number, ms: number): number {
  const { attack, decay, sustain, release } = envelope;
  if (ms > noteOffMs) {
    return envelopeLevel(envelope, noteOffMs, noteOffMs) * Math.max(0, 1 - (ms - noteOffMs) / release);
  }
  if (ms < attack) return ms / attack;
  return ms < attack + decay ? 1 - ((1 - sustain) * (ms - attack)) / decay : sustain;
}

/** Longest time of a stage. */
const LONGEST_MS = 10_000;
/** Shorter times differ by even steps, longer ones by even factors. */
const BEND_MS = 5;
/** Part of the graph's width for the longest attack, decay or release. */
const STAGE_WIDTH = 0.3;
/** The held note, whose length the envelope does not know. */
const HOLD_WIDTH = 1 - 3 * STAGE_WIDTH;

const bend = Math.log(1 + LONGEST_MS / BEND_MS);
/** Part of the graph's width for a stage of `ms`. */
export const stageWidth = (ms: number): number => (STAGE_WIDTH * Math.log(1 + ms / BEND_MS)) / bend;
export const stageMs = (width: number): number => BEND_MS * (Math.exp((width / STAGE_WIDTH) * bend) - 1);

/** Where the stages end, as parts of the graph's width. */
export function stageEnds({ attack, decay, release }: EnvelopeSettings) {
  const attackEnd = stageWidth(attack);
  const decayEnd = attackEnd + stageWidth(decay);
  const holdEnd = decayEnd + HOLD_WIDTH;
  return { attackEnd, decayEnd, holdEnd, releaseEnd: holdEnd + stageWidth(release) };
}

/** Level 0..1 at a position 0..1 of the graph; null after the release. */
export function drawnLevel(envelope: EnvelopeSettings, position: number): number | null {
  const { attack, decay, release } = envelope;
  const { attackEnd, decayEnd, holdEnd, releaseEnd } = stageEnds(envelope);
  if (position > releaseEnd) return null;
  const holdMs = 1;
  const noteOff = attack + decay + holdMs;
  const [start, end, startMs, lengthMs] =
    position < attackEnd
      ? [0, attackEnd, 0, attack]
      : position < decayEnd
        ? [attackEnd, decayEnd, attack, decay]
        : position <= holdEnd
          ? [decayEnd, holdEnd, attack + decay, holdMs]
          : [holdEnd, releaseEnd, noteOff, release];
  return envelopeLevel(envelope, noteOff, startMs + (lengthMs * (position - start)) / (end - start));
}
