// The sign of a looped clip: a loop arrow and how often the loop is played (T-220).
import type { ClipSpan } from "../arrangement/clipLoop";
import { loopRepeats } from "../arrangement/clipLoop";
import "./LoopSign.css";

/** Nothing for a clip without a loop. */
export function LoopSign({ clip, title, testId }: { clip: ClipSpan; title?: string; testId?: string }) {
  const repeats = loopRepeats(clip);
  if (repeats === null) return null;
  return (
    <span
      className="loop-sign"
      title={title}
      role="img"
      aria-label={title ?? `Loop, plays ${repeats} times`}
      data-testid={testId}
      data-repeats={repeats}
    >
      <svg viewBox="0 0 12 10" aria-hidden="true">
        <path d="M8 2H3.5a3 3 0 0 0 0 6h5a3 3 0 0 0 2.6-4.5" />
        <path d="M6.5 0 8.5 2 6.5 4" />
      </svg>
      {repeats}×
    </span>
  );
}
