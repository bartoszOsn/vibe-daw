// Fixed sizes and row order shared by the parts of the piano roll.
import { PITCH_COUNT, TOP_PITCH } from "./pianoRollMath";

/** Fixed sizes in CSS px, shared with the CSS through custom properties set on the root element. */
export const KEYS_WIDTH = 56;
export const RULER_HEIGHT = 20;

/** Every MIDI pitch in the order of the rows. */
export const PITCHES_TOP_DOWN = Array.from({ length: PITCH_COUNT }, (_, index) => TOP_PITCH - index);
