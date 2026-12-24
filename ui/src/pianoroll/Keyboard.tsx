// The piano keyboard on the left of the piano roll: the key of the row under the mouse lights up with its
// name, and pressing a key plays it (usePianoKeys).
import { memo, useSyncExternalStore } from "react";
import { PITCHES_TOP_DOWN } from "./pianoRollLayout";
import { isBlackKey, noteName } from "./pianoRollMath";
import type { PianoKeys } from "./usePianoKeys";
import "./Keyboard.css";

/** Row height from which every key is labelled; below it only the C keys are. */
const LABEL_ALL_KEYS_ROW_PX = 16;

const Key = memo(function Key({
  pitch,
  hovered,
  pressed,
  labelled,
}: {
  pitch: number;
  hovered: boolean;
  pressed: boolean;
  labelled: boolean;
}) {
  const name = noteName(pitch);
  const black = isBlackKey(pitch);
  return (
    <div
      className={black ? "pianoroll-key pianoroll-key-black" : "pianoroll-key pianoroll-key-white"}
      // The mouse plays the keys; without a way to do that here they would only be 128 loose names.
      aria-hidden="true"
      data-testid={`pianoroll-key-${String(pitch)}`}
      data-pitch={pitch}
      data-note-name={name}
      data-octave-start={pitch % 12 === 0 || undefined}
      data-hovered={hovered || undefined}
      data-pressed={pressed || undefined}
      title={`${name} (${String(pitch)})`}
    >
      {labelled || hovered || pressed ? <span className="pianoroll-key-label">{name}</span> : null}
    </div>
  );
});

/** Piano keys, highest pitch first; C keys (and every key when rows are tall enough) show their name. */
export const Keyboard = memo(function Keyboard({
  rowHeight,
  store,
  onPointerDown,
  onPointerLost,
}: {
  rowHeight: number;
  store: PianoKeys["store"];
  onPointerDown: PianoKeys["onKeyPointerDown"];
  onPointerLost: PianoKeys["onKeyPointerLost"];
}) {
  const { hovered, pressed } = useSyncExternalStore(store.subscribe, store.getSnapshot);
  const labelAll = rowHeight >= LABEL_ALL_KEYS_ROW_PX;
  return (
    <div
      className="pianoroll-keys"
      role="group"
      aria-label="Piano keyboard"
      data-testid="pianoroll-keys"
      onPointerDown={onPointerDown}
      onLostPointerCapture={onPointerLost}
      // A menu (Ctrl+click on macOS) would swallow the release of the pressed key.
      onContextMenu={(event) => event.preventDefault()}
    >
      {PITCHES_TOP_DOWN.map((pitch) => (
        <Key
          key={pitch}
          pitch={pitch}
          hovered={pitch === hovered}
          pressed={pitch === pressed}
          labelled={labelAll || pitch % 12 === 0}
        />
      ))}
    </div>
  );
});
