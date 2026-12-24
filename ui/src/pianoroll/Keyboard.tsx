// The piano keyboard on the left of the piano roll.
import { memo } from "react";
import { PITCHES_TOP_DOWN } from "./pianoRollLayout";
import { isBlackKey, noteName } from "./pianoRollMath";

/** Row height from which every key is labelled; below it only the C keys are. */
const LABEL_ALL_KEYS_ROW_PX = 16;

/** Piano keys, highest pitch first; C keys (and every key when rows are tall enough) show their name. */
export const Keyboard = memo(function Keyboard({ rowHeight }: { rowHeight: number }) {
  const labelAll = rowHeight >= LABEL_ALL_KEYS_ROW_PX;
  return (
    <div className="pianoroll-keys" role="img" aria-label="Piano keyboard" data-testid="pianoroll-keys">
      {PITCHES_TOP_DOWN.map((pitch) => {
        const name = noteName(pitch);
        const black = isBlackKey(pitch);
        return (
          <div
            key={pitch}
            className={black ? "pianoroll-key pianoroll-key-black" : "pianoroll-key pianoroll-key-white"}
            data-testid={`pianoroll-key-${String(pitch)}`}
            data-pitch={pitch}
            data-note-name={name}
            data-octave-start={pitch % 12 === 0 || undefined}
            title={`${name} (${String(pitch)})`}
          >
            {labelAll || pitch % 12 === 0 ? <span className="pianoroll-key-label">{name}</span> : null}
          </div>
        );
      })}
    </div>
  );
});
