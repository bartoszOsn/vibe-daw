// The line where Ctrl+V pastes after a click on empty space (T-173).
import "./PasteMarker.css";

export function PasteMarker({
  beat,
  offsetBeats,
  pixelsPerBeat,
}: {
  /** Content beat. */
  beat: number;
  /** Song beat of content beat 0 minus the first shown beat. */
  offsetBeats: number;
  pixelsPerBeat: number;
}) {
  return (
    <div
      className="pianoroll-paste-marker"
      style={{ left: `${String((offsetBeats + beat) * pixelsPerBeat)}px` }}
      aria-hidden="true"
      data-testid="pianoroll-paste-marker"
      data-beat={beat}
    />
  );
}
