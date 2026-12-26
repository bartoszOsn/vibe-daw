// The eight pads of the drum synth (T-169). Pressing one plays its drum at once (track.playNote, as a piano key) and selects
// it. A pad lights up when the engine reports a hit of its drum (live.data, drumHits), whoever played it: a clip, a
// keyboard, an agent or the pad itself. Lights are started without React.
import type { DrumSynthDrum } from "@vibe-daw/schema";
import { useEffect, useRef } from "react";
import { liveDataOf } from "../../engine/liveData";
import { DEFAULT_VELOCITY } from "../../pianoroll/notePreview";
import { noteName } from "../../pianoroll/pianoRollMath";
import { usePanel } from "../panelContext";
import { useOnScreen } from "../useOnScreen";
import { type DrumDefinition, DRUMS } from "./drums";

/** Short enough that fast sixteenth notes still blink. */
const LIGHT_MS = 220;

/** Brighter for a harder hit, but the softest can be seen. */
export const lightOf = (velocity: number): number => 0.35 + 0.65 * (velocity / 127);

function flash(light: HTMLElement, velocity: number): void {
  for (const running of light.getAnimations()) running.cancel();
  const opacity = lightOf(velocity);
  light.animate([{ opacity }, { opacity, offset: 0.3 }, { opacity: 0 }], LIGHT_MS);
}

export function DrumPads({
  selected,
  onSelect,
}: {
  selected: DrumSynthDrum;
  onSelect: (drum: DrumSynthDrum) => void;
}) {
  const { client, device, trackId, canEdit, onError } = usePanel();
  const ref = useRef<HTMLDivElement>(null);
  const lights = useRef(new Map<DrumSynthDrum, HTMLElement>());
  const onScreen = useOnScreen(ref);
  useEffect(() => {
    if (!onScreen) return;
    return liveDataOf(client).subscribe({ deviceId: device.id }, (data) => {
      for (const { drum, velocity } of data?.drumHits ?? []) {
        const light = lights.current.get(drum);
        if (light !== undefined) flash(light, velocity);
      }
    });
  }, [client, device.id, onScreen]);

  const press = ({ id, name, note }: DrumDefinition): void => {
    onSelect(id);
    if (!canEdit) return; // no connection
    client
      .call("track.playNote", { trackId, pitch: note, velocity: DEFAULT_VELOCITY })
      .catch((reason: unknown) =>
        onError(`Could not play the ${name}: ${reason instanceof Error ? reason.message : String(reason)}`),
      );
  };
  return (
    <div className="drum-pads" role="group" aria-label={`${device.name} pads`} ref={ref}>
      {DRUMS.map((drum) => (
        <button
          key={drum.id}
          type="button"
          className="drum-pad"
          aria-label={`${device.name} ${drum.name} pad`}
          aria-pressed={drum.id === selected}
          title={`${drum.name}, key ${noteName(drum.note)}: click or Enter plays and selects it`}
          data-testid={`drum-pad-${device.id}-${drum.id}`}
          // On the press, not the release: a drum is hit.
          onPointerDown={(event) => {
            if (event.button === 0) press(drum);
          }}
          // One hit per press: a held Enter would click again and again.
          onKeyDown={(event) => {
            if (event.key === "Enter" && event.repeat) event.preventDefault();
          }}
          // Only from the keyboard or a screen reader; a click of the mouse has a count.
          onClick={(event) => {
            if (event.detail === 0) press(drum);
          }}
        >
          <span
            className="drum-pad-light"
            aria-hidden="true"
            ref={(element) => {
              if (element === null) lights.current.delete(drum.id);
              else lights.current.set(drum.id, element);
            }}
          />
          <span className="drum-pad-name">{drum.name}</span>
          <span className="drum-pad-key">{noteName(drum.note)}</span>
        </button>
      ))}
    </div>
  );
}
