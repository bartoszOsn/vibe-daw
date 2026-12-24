// Text typed into a number field (T-161).

/**
 * The typed text as the engine reads it: a decimal comma ("1,2 kHz", as a Polish user types it) becomes a point and
 * a typographic minus a hyphen. Anything that is not one number with an optional unit is left alone, so the engine
 * can refuse it.
 */
export function normalizeNumberText(typed: string): string {
  const text = typed.trim().replace(/^\u2212/, "-");
  return text.replace(/^([+-]?\d*),(\d+)(?=[^\d.,]*$)/, "$1.$2");
}
