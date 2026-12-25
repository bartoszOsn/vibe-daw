// Bars.beats ruler of the piano roll.
import type { TimeSignature } from "@vibe-daw/schema";
import type { ReactNode } from "react";
import { rulerMarks } from "../arrangement/timeline";
import type { BeatRange } from "./pianoRollMath";

/** Bars.beats ruler over the note area; only the marks in the visible range are rendered. */
export function PianoRollRuler({
  signature,
  range,
  pixelsPerBeat,
  scrollLeft,
  viewWidth,
  children,
}: {
  signature: TimeSignature;
  range: BeatRange;
  pixelsPerBeat: number;
  scrollLeft: number;
  viewWidth: number;
  /** Drawn over the marks (the loop brace). */
  children?: ReactNode;
}) {
  const originPx = range.start * pixelsPerBeat;
  const marks = rulerMarks(
    signature,
    pixelsPerBeat,
    originPx + scrollLeft,
    originPx + scrollLeft + viewWidth,
  );
  return (
    <div className="pianoroll-ruler" role="img" aria-label="Clip ruler" data-testid="pianoroll-ruler">
      {marks.map((mark) => {
        const left = `${String((mark.beat - range.start) * pixelsPerBeat)}px`;
        return mark.tick === 1 ? (
          <span
            key={`b${String(mark.bar)}`}
            className="pianoroll-ruler-bar"
            style={{ left }}
            data-testid={`pianoroll-ruler-bar-${String(mark.bar)}`}
            data-bar={mark.bar}
            data-beat={mark.beat}
          >
            {mark.label}
          </span>
        ) : (
          <span
            key={`t${String(mark.bar)}.${String(mark.tick)}`}
            className={
              mark.label === ""
                ? "pianoroll-ruler-tick"
                : "pianoroll-ruler-tick pianoroll-ruler-tick-labelled"
            }
            style={{ left }}
            data-bar={mark.bar}
            data-tick={mark.tick}
            data-beat={mark.beat}
          >
            {mark.label}
          </span>
        );
      })}
      {children}
    </div>
  );
}
