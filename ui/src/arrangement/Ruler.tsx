import type { TimeSignature } from "@vibe-daw/schema";
import type { PointerEvent as ReactPointerEvent, ReactNode } from "react";
import { formatSeconds, rulerMarks } from "./timeline";

/**
 * Bars.beats ruler over the lanes. Only the marks in the visible range [scrollLeft, scrollLeft + viewWidth]
 * are rendered, so its cost does not grow with the song length or zoom. A primary-button press calls
 * `onPressBeat` with the beat under the pointer (T-032: click sets the playhead position); `children` are
 * drawn over the marks (the playhead marker).
 */
export function Ruler({
  signature,
  tempoBpm,
  pixelsPerBeat,
  scrollLeft,
  viewWidth,
  onPressBeat,
  children,
}: {
  signature: TimeSignature;
  tempoBpm: number;
  pixelsPerBeat: number;
  scrollLeft: number;
  viewWidth: number;
  onPressBeat?: ((beat: number) => void) | undefined;
  children?: ReactNode;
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
      title={onPressBeat === undefined ? undefined : "Click to move the playhead"}
      onPointerDown={(event: ReactPointerEvent<HTMLDivElement>) => {
        if (onPressBeat === undefined || event.button !== 0) return;
        const left = event.currentTarget.getBoundingClientRect().left;
        onPressBeat(Math.max(0, (event.clientX - left) / pixelsPerBeat));
      }}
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
      {children}
    </div>
  );
}
