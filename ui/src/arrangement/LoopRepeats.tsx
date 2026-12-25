// Drawing the repeats of a looped clip (T-219). One pass of the loop is drawn once, as an SVG shape, and every repeat in
// view refers to it (<use>), so the number of elements depends on the view and not on the clip, and a changed
// note or waveform shows in all repeats. A repeat narrower than MIN_REPEAT_PX is not drawn on its own: one shape
// stands for all repeats in view.
import type { Clip, ClipLoop } from "@vibe-daw/schema";
import { type ReactNode, type SVGProps, useContext, useId } from "react";
import {
  type BeatRange,
  DrawnRangeContext,
  markedRepeats,
  MIN_REPEAT_PX,
  repeatsInRange,
  repeatStart,
} from "./clipRepeats";

/** The drawn part of the timeline in beats from the clip start. */
function useDrawnRange(clip: Clip): BeatRange {
  const { from, to } = useContext(DrawnRangeContext);
  return { from: from - clip.start, to: to - clip.start };
}

const areSeparate = (loop: ClipLoop, pixelsPerBeat: number): boolean =>
  loop.length * pixelsPerBeat >= MIN_REPEAT_PX;

/** An SVG over the repeats in view. `pass` draws one pass: x in beats from the loop start, y from 0 to `rows`. */
export function LoopRepeats({
  clip,
  loop,
  pixelsPerBeat,
  rows,
  pass,
  ...svgProps
}: {
  clip: Clip;
  loop: ClipLoop;
  pixelsPerBeat: number;
  rows: number;
  /** One pass; `dense` when it stands for many repeats that are too narrow to be told apart. */
  pass: (dense: boolean) => ReactNode;
} & Omit<SVGProps<SVGSVGElement>, "clip">) {
  const id = useId();
  const repeats = repeatsInRange(loop, clip.length, useDrawnRange(clip));
  const [first] = repeats;
  if (first === undefined) return null;
  const separate = areSeparate(loop, pixelsPerBeat);
  const beats = repeats.length * loop.length;
  return (
    <svg
      viewBox={`0 0 ${String(beats)} ${String(rows)}`}
      preserveAspectRatio="none"
      aria-hidden="true"
      {...svgProps}
      style={{
        left: `${String(repeatStart(loop, first) * pixelsPerBeat)}px`,
        width: `${String(beats * pixelsPerBeat)}px`,
      }}
    >
      {separate ? (
        <>
          <defs>
            <g id={id}>{pass(false)}</g>
          </defs>
          {repeats.map((repeat, index) => (
            <use
              key={repeat}
              href={`#${id}`}
              x={index * loop.length}
              data-testid="clip-repeat"
              data-repeat={repeat}
              data-start={repeatStart(loop, repeat)}
            />
          ))}
        </>
      ) : (
        <g transform={`scale(${String(repeats.length)} 1)`} data-testid="clip-repeats-dense">
          {pass(true)}
        </g>
      )}
    </svg>
  );
}

/** Notches at the top and bottom edge of the clip where a repeat begins, as in Ableton Live. */
export function LoopMarks({
  clip,
  loop,
  pixelsPerBeat,
}: {
  clip: Clip;
  loop: ClipLoop;
  pixelsPerBeat: number;
}) {
  const range = useDrawnRange(clip);
  if (!areSeparate(loop, pixelsPerBeat)) return null;
  return markedRepeats(loop, clip.length, range).map((repeat) => (
    <div
      key={repeat}
      className="clip-loop-mark"
      style={{ left: `${String(repeatStart(loop, repeat) * pixelsPerBeat)}px` }}
      aria-hidden="true"
      data-testid="clip-loop-mark"
      data-start={repeatStart(loop, repeat)}
    />
  ));
}

/** The sign in the title bar of a looped clip. */
export function LoopSign() {
  return (
    <svg className="clip-loop-sign" viewBox="0 0 16 16" aria-hidden="true" data-testid="clip-loop-sign">
      <path d="M11 1.5 14 4.5 11 7.5M14 4.5H5A3 3 0 0 0 2 7.5V8.5M5 14.5 2 11.5 5 8.5M2 11.5H11A3 3 0 0 0 14 8.5V7.5" />
    </svg>
  );
}
