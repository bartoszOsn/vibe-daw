import type { TimeSignature } from "@vibe-daw/schema";
import { formatSeconds, rulerMarks } from "./timeline";

/**
 * Bars.beats ruler over the lanes. Only the marks in the visible range [scrollLeft, scrollLeft + viewWidth]
 * are rendered, so its cost does not grow with the song length or zoom.
 */
export function Ruler({
  signature,
  tempoBpm,
  pixelsPerBeat,
  scrollLeft,
  viewWidth,
}: {
  signature: TimeSignature;
  tempoBpm: number;
  pixelsPerBeat: number;
  scrollLeft: number;
  viewWidth: number;
}) {
  const marks = rulerMarks(signature, pixelsPerBeat, scrollLeft, scrollLeft + viewWidth);
  return (
    <div
      className="ruler"
      data-testid="ruler"
      role="img"
      aria-label="Timeline ruler"
      data-pixels-per-beat={pixelsPerBeat}
      data-time-signature={`${String(signature.numerator)}/${String(signature.denominator)}`}
    >
      {marks.map((mark) =>
        mark.tick === 1 ? (
          <span
            key={`b${String(mark.bar)}`}
            className="ruler-bar"
            style={{ left: `${String(mark.beat * pixelsPerBeat)}px` }}
            title={`Bar ${String(mark.bar)} · ${formatSeconds(mark.beat, tempoBpm)}`}
            data-testid={`ruler-bar-${String(mark.bar)}`}
            data-bar={mark.bar}
            data-beat={mark.beat}
          >
            {mark.label}
          </span>
        ) : (
          <span
            key={`t${String(mark.bar)}.${String(mark.tick)}`}
            className={mark.label === "" ? "ruler-tick" : "ruler-tick ruler-tick-labelled"}
            style={{ left: `${String(mark.beat * pixelsPerBeat)}px` }}
            data-bar={mark.bar}
            data-tick={mark.tick}
            data-beat={mark.beat}
          >
            {mark.label}
          </span>
        ),
      )}
    </div>
  );
}
