// The gain axis of a filter curve and how a point on it moves the resonance: shared by the panels of the filter (T-164)
// and of the synth (T-167).
import { decibelAxis, factorStep, roundToStep } from "../graphAxis";
import { dbToResonance, resonanceToDb } from "./filterResponse";

/** The resonance reaches from -6 to +20 dB; below, two and a half octaves of the slope. */
export const filterGainAxis = decibelAxis(-32, 24, 12, true);

/** Resonance (a factor) to its height on the gain axis. */
export const resonanceScale = {
  toPosition: (resonance: number): number => filterGainAxis.toPosition(resonanceToDb(resonance)),
  toValue: (position: number): number => dbToResonance(filterGainAxis.toValue(position)),
};
export const roundResonance = (value: number): number => roundToStep(value, 0.001);
export const resonanceStep = factorStep(0.001);
