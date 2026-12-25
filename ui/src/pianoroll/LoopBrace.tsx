// The loop of a looped clip on the piano roll's ruler (T-220).
import type { Clip } from "@vibe-daw/schema";
import { LoopSign } from "../components/LoopSign";
import type { NotesRange } from "./noteRange";
import "./LoopBrace.css";

export function LoopBrace({
  clip,
  range,
  offsetBeats,
  pixelsPerBeat,
}: {
  clip: Clip;
  /** The loop in content beats. */
  range: NotesRange;
  /** Song beat of content beat 0 minus the first shown beat. */
  offsetBeats: number;
  pixelsPerBeat: number;
}) {
  return (
    <div
      className="pianoroll-loop-brace"
      style={{
        left: `${String((offsetBeats + range.start) * pixelsPerBeat)}px`,
        width: `${String((range.end - range.start) * pixelsPerBeat)}px`,
      }}
      data-testid="pianoroll-loop-brace"
    >
      <LoopSign clip={clip} />
    </div>
  );
}
