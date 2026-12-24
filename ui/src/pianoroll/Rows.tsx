// Row backgrounds of the piano roll's note area.
import { memo } from "react";
import { PITCHES_TOP_DOWN } from "./pianoRollLayout";
import { isBlackKey } from "./pianoRollMath";

/** Row backgrounds of the note area: darker rows for black keys, a stronger line under every C. */
export const Rows = memo(function Rows() {
  return (
    <div className="pianoroll-rows" aria-hidden="true">
      {PITCHES_TOP_DOWN.map((pitch) => (
        <div
          key={pitch}
          className={isBlackKey(pitch) ? "pianoroll-row pianoroll-row-black" : "pianoroll-row"}
          data-octave-start={pitch % 12 === 0 || undefined}
        />
      ))}
    </div>
  );
});
