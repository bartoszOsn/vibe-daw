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
  MIN_MARKED_REPEAT_PX,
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

/** Half the width and the height of a notch, in px. */
const NOTCH_HALF_PX = 4;
const NOTCH_HEIGHT_PX = 3;
/** The line begins below the title (--size-clip-title), so it does not cross the clip name. */
const LINE_START_PX = 14;
/** Longer than any clip is high; the clip cuts the line off. */
const LINE_LENGTH_PX = 1000;

/**
 * Where a repeat begins: a notch at the top edge of the clip, as in Ableton Live, and a thin line through its body. One
 * path for all marks in view, as clips with hundreds of repeats must scroll smoothly. It must stay between the title and
 * the body of the clip, so that notes and waveforms are drawn over it.
 */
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
  if (loop.length * pixelsPerBeat < MIN_MARKED_REPEAT_PX) return null;
  const repeats = markedRepeats(loop, clip.length, range);
  const [first] = repeats;
  if (first === undefined) return null;
  // x from the first mark: large numbers would lose their fractions in a long clip.
  const path = repeats
    .map((repeat) => {
      const x = (repeat - first) * loop.length * pixelsPerBeat;
      return (
        `M${String(x - NOTCH_HALF_PX)} 0h${String(2 * NOTCH_HALF_PX)}l${String(-NOTCH_HALF_PX)} ${String(NOTCH_HEIGHT_PX)}z` +
        `m${String(NOTCH_HALF_PX - 0.5)} ${String(LINE_START_PX)}h1v${String(LINE_LENGTH_PX)}h-1z`
      );
    })
    .join("");
  return (
    <svg
      className="clip-loop-marks"
      style={{ left: `${String(repeatStart(loop, first) * pixelsPerBeat)}px` }}
      aria-hidden="true"
      data-testid="clip-loop-marks"
    >
      <path d={path} />
    </svg>
  );
}
