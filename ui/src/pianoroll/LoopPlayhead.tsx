// The playhead in the piano roll of a looped clip (T-220): it runs through the loop once in every repeat. Like the
// arrangement's playhead it reads the position itself, so only this element is drawn again while playing.
import type { Clip } from "@vibe-daw/schema";
import { memo } from "react";
import { contentBeatAt } from "../arrangement/clipLoop";
import { type TransportStore, useTransportValue } from "../transport/transportStore";
import "./LoopPlayhead.css";

export const LoopPlayhead = memo(function LoopPlayhead({
  store,
  clip,
  offsetBeats,
  pixelsPerBeat,
}: {
  store: TransportStore;
  clip: Clip;
  /** Song beat of content beat 0 minus the first shown beat. */
  offsetBeats: number;
  pixelsPerBeat: number;
}) {
  const position = useTransportValue(store, (state) => state?.position ?? null);
  const beat = position === null ? null : contentBeatAt(clip, position);
  if (beat === null) return null;
  return (
    <div
      className="pianoroll-playhead"
      style={{ transform: `translateX(${String((offsetBeats + beat) * pixelsPerBeat)}px)` }}
      aria-hidden="true"
      data-testid="pianoroll-playhead"
      data-position={position}
      data-beat={beat}
    />
  );
});
