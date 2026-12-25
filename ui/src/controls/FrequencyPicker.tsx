// The frequency picker (T-162, PRD 9.8): a button with a small piano next to every control of a frequency in Hz. A
// ValueSlider or ValueKnob shows it when it gets the `frequency` prop; useParameterControl gives that to every
// parameter of type "frequency". Only the frequency is set; the note is not kept anywhere.
// - A click on a key, or Enter, sets its frequency at once as one undo step, and the popup stays open to try others.
// - Enter or a click on the key that is set already closes the popup, so a double click chooses and closes.
// - Escape brings back the value from before the first choice, as one more undo step, and closes. If the control shows
//   a value that was not chosen here (an agent has changed it, or the choice was undone), Escape leaves it.
// - Arrow keys left and right: a semitone; up and down, Page Up and Page Down: an octave; Home and End: the range.
// - Tab, a click outside, scrolling the control, anything that moves it out of sight, a lost connection or the control's
//   removal close the popup and keep the value.
import {
  type KeyboardEvent as ReactKeyboardEvent,
  type MouseEvent as ReactMouseEvent,
  type RefObject,
  useEffect,
  useEffectEvent,
  useLayoutEffect,
  useRef,
  useState,
} from "react";
import { createPortal } from "react-dom";
import { isBlackKey, noteName } from "../pianoroll/pianoRollMath";
import { placeNextTo } from "./placeNextTo";
import { frequencyOfPitch, nearestPitch, type PitchRange, pitchesBetween } from "./pitchFrequency";
import "./frequencyPicker.css";

/** What a control needs to offer the picker. */
export interface FrequencyChoice {
  /** The shown value in Hz, or null if it is not known. */
  hz: number | null;
  /** Range in Hz; absent if it is not known. */
  min?: number | undefined;
  max?: number | undefined;
  /** Sets the frequency as one undo step: the control's new `value`, or why it was refused. */
  pick: (hz: number) => Promise<{ value: number } | { refusal: string }>;
  /** Remembers the shown value; the returned function sets it again as one undo step. */
  restorePoint: () => () => void;
}

interface PickerProps {
  /** Accessible name of the control. */
  label: string;
  /** The control's value, as `pick` returns it. */
  value: number;
  frequency: FrequencyChoice;
  onRefused: (message: string) => void;
}

interface Choice {
  id: symbol;
  pitch: number;
}

const OCTAVE = 12;
const SHOWN_OCTAVES = 2;

export function FrequencyPicker({
  enabled,
  onOpen,
  ...props
}: PickerProps & {
  enabled: boolean;
  /** Called before the popup opens, to finish a change in progress. */
  onOpen: () => void;
}) {
  const buttonRef = useRef<HTMLButtonElement>(null);
  const [open, setOpen] = useState(false);
  // Closed by a lost connection for good: it must not come back with the connection.
  if (open && !enabled) setOpen(false);
  const pitches = pitchesBetween(props.frequency.min, props.frequency.max);
  if (pitches === null) return null;
  return (
    <>
      <button
        ref={buttonRef}
        type="button"
        className="frequency-picker-button"
        aria-label={`${props.label}: choose a note`}
        aria-haspopup="dialog"
        aria-expanded={open}
        title="Choose the frequency of a note on a keyboard"
        disabled={!enabled}
        onClick={(event) => {
          if (event.detail > 1) return; // a double click opens it, too
          if (!open) onOpen();
          setOpen(!open);
        }}
      >
        <svg viewBox="0 0 12 10" width="12" height="10" aria-hidden="true">
          <path className="frequency-picker-icon-white" d="M0.5 0.5h11v9h-11z" />
          <path className="frequency-picker-icon-black" d="M3 0.5h2v5h-2zM7 0.5h2v5h-2z" />
          <path className="frequency-picker-icon-line" d="M4 5.5v4M8 5.5v4" />
        </svg>
      </button>
      {open ? (
        <KeyboardPopup
          {...props}
          pitches={pitches}
          buttonRef={buttonRef}
          onClose={(restoreFocus) => {
            setOpen(false);
            if (restoreFocus) buttonRef.current?.focus();
          }}
        />
      ) : null}
    </>
  );
}

const clamp = (value: number, low: number, high: number): number => Math.max(low, Math.min(high, value));
const octaveOf = (pitch: number): number => Math.floor(pitch / OCTAVE);
const describe = (pitch: number): string => `${noteName(pitch)} \u00b7 ${String(frequencyOfPitch(pitch))} Hz`;

function KeyboardPopup({
  label,
  value,
  frequency,
  onRefused,
  pitches: { low, high },
  buttonRef,
  onClose,
}: PickerProps & {
  pitches: PitchRange;
  buttonRef: RefObject<HTMLButtonElement | null>;
  onClose: (restoreFocus: boolean) => void;
}) {
  const popupRef = useRef<HTMLDivElement>(null);
  const activeRef = useRef<HTMLButtonElement>(null);
  const nearest = nearestPitch(frequency.hz);
  const marked = nearest === null ? null : clamp(nearest, low, high);
  /** The key with the focus. */
  const [active, setActive] = useState(() => marked ?? clamp(69, low, high));
  const firstOctave = (octave: number): number =>
    clamp(octave, octaveOf(low), Math.max(octaveOf(low), octaveOf(high) - SHOWN_OCTAVES + 1));
  const [first, setFirst] = useState(() => firstOctave(octaveOf(active)));
  const [hovered, setHovered] = useState<number | null>(null);
  const [refusal, setRefusal] = useState<string | null>(null);
  /** The last choice and the control's value it led to: a plugin may show 131 Hz for 130.81 Hz. */
  const [chosen, setChosen] = useState<Choice & { value: number }>();
  const restore = useRef<(() => void) | null>(null);
  /** The values that choices of this popup led to, since `restore`. */
  const ownValues = useRef(new Set<number>());
  /** The newest choice, until the control shows it. */
  const sending = useRef<Choice | null>(null);
  const closed = useRef(false);
  // Not already when the answer arrives: a key press can come before React has rendered it, and would still see the
  // control's old value (T-165).
  useLayoutEffect(() => {
    if (chosen !== undefined && sending.current?.id === chosen.id) sending.current = null;
  }, [chosen]);

  const setPitch =
    chosen?.value === value
      ? chosen.pitch
      : marked !== null && frequency.hz !== null && Math.abs(frequencyOfPitch(marked) - frequency.hz) < 0.005
        ? marked
        : null;

  const close = (restoreFocus: boolean): void => {
    closed.current = true;
    onClose(restoreFocus);
  };

  const move = (pitch: number): void => {
    const next = clamp(pitch, low, high);
    const octave = octaveOf(next);
    setActive(next);
    setHovered(null);
    setRefusal(null);
    if (octave < first) setFirst(firstOctave(octave));
    else if (octave >= first + SHOWN_OCTAVES) setFirst(firstOctave(octave - SHOWN_OCTAVES + 1));
  };
  const turnOctave = (direction: 1 | -1): void => {
    setFirst(firstOctave(first + direction));
    setActive(clamp(active + direction * OCTAVE, low, high));
    setHovered(null);
    setRefusal(null);
  };

  /** Whether the value is the work of this popup, so that Escape may take it back. */
  const showsOwnChoice = (): boolean => sending.current !== null || ownValues.current.has(value);

  const choose = async (pitch: number): Promise<void> => {
    setActive(pitch);
    if (pitch === (sending.current?.pitch ?? setPitch)) {
      close(true);
      return;
    }
    setRefusal(null);
    if (!showsOwnChoice()) {
      restore.current = frequency.restorePoint();
      ownValues.current.clear();
    }
    const choice: Choice = { id: Symbol(), pitch };
    sending.current = choice;
    const result = await frequency.pick(frequencyOfPitch(pitch));
    const newest = sending.current === choice;
    if ("value" in result) {
      ownValues.current.add(result.value);
      if (newest) setChosen({ ...choice, value: result.value });
      return;
    }
    if (newest) sending.current = null;
    if (closed.current) onRefused(result.refusal);
    else if (newest) setRefusal(result.refusal);
  };

  // After every render: the control moves when a device before it is added or removed.
  useLayoutEffect(() => {
    if (popupRef.current !== null && buttonRef.current !== null)
      placeNextTo(popupRef.current, buttonRef.current);
  });
  useLayoutEffect(() => {
    activeRef.current?.focus({ preventScroll: true });
  }, [active, first]);

  const closeForPointer = useEffectEvent(() => close(false));
  useEffect(() => {
    const popup = popupRef.current;
    const button = buttonRef.current;
    if (popup === null || button === null) return;
    const inside = (target: EventTarget | null): boolean =>
      target instanceof Node && (popup.contains(target) || button.contains(target));
    const onPointerDown = (event: PointerEvent): void => {
      if (!inside(event.target)) closeForPointer();
    };
    // Something else took the focus, such as a dialog opened by a shortcut.
    const onFocusIn = (event: FocusEvent): void => {
      if (!inside(event.target)) closeForPointer();
    };
    // Only what moves the control: the arrangement scrolls by itself during playback.
    const onScroll = (event: Event): void => {
      if (event.target instanceof Node && event.target.contains(button)) closeForPointer();
    };
    const onResize = (): void => placeNextTo(popup, button);
    // Moved out of sight without scrolling, e.g. by devices that an agent has added before this one.
    let seen = false;
    const observer = new IntersectionObserver((entries) => {
      const inSight = entries[entries.length - 1]?.isIntersecting === true;
      if (seen && !inSight) closeForPointer();
      seen ||= inSight;
    });
    observer.observe(button);
    window.addEventListener("pointerdown", onPointerDown, true);
    window.addEventListener("focusin", onFocusIn);
    window.addEventListener("scroll", onScroll, true);
    window.addEventListener("resize", onResize);
    return () => {
      observer.disconnect();
      window.removeEventListener("pointerdown", onPointerDown, true);
      window.removeEventListener("focusin", onFocusIn);
      window.removeEventListener("scroll", onScroll, true);
      window.removeEventListener("resize", onResize);
    };
  }, [buttonRef]);

  const onKeyDown = (event: ReactKeyboardEvent): void => {
    // The app's shortcuts keep working: Space plays, F9 records, Ctrl+Z undoes a choice.
    if (event.ctrlKey || event.metaKey || event.altKey || event.key === " " || event.key === "F9") return;
    // Every other key belongs to the popup: React also passes it to the device around the control, and Delete would
    // remove that.
    event.stopPropagation();
    const actions: Partial<Record<string, () => void>> = {
      ArrowRight: () => move(active + 1),
      ArrowLeft: () => move(active - 1),
      ArrowUp: () => move(active + OCTAVE),
      ArrowDown: () => move(active - OCTAVE),
      PageUp: () => move(active + OCTAVE),
      PageDown: () => move(active - OCTAVE),
      Home: () => move(low),
      End: () => move(high),
      Enter: () => {
        if (!event.repeat) void choose(active);
      },
      Escape: () => {
        if (showsOwnChoice()) restore.current?.();
        close(true);
      },
      Tab: () => close(true),
    };
    const action = actions[event.key];
    if (action === undefined) return;
    event.preventDefault();
    action();
  };

  const stop = (event: ReactMouseEvent): void => event.stopPropagation();
  const octaveButton = (direction: 1 | -1) => (
    <button
      type="button"
      className="frequency-picker-octave"
      aria-label={direction > 0 ? "Octave up" : "Octave down"}
      title={direction > 0 ? "Octave up (Page Up)" : "Octave down (Page Down)"}
      tabIndex={-1} // Page Up and Page Down do the same
      aria-disabled={firstOctave(first + direction) === first}
      onClick={() => {
        if (firstOctave(first + direction) !== first) turnOctave(direction);
      }}
    >
      {direction > 0 ? "\u203a" : "\u2039"}
    </button>
  );
  const keys = Array.from({ length: SHOWN_OCTAVES * OCTAVE }, (_, index) => first * OCTAVE + index);
  return createPortal(
    <div
      ref={popupRef}
      className="frequency-picker"
      role="dialog"
      aria-label={`${label}: note`}
      onKeyDown={onKeyDown}
      onMouseDown={(event) => event.preventDefault()} // the focus stays on the active key
      onClick={stop}
      onContextMenu={(event) => {
        event.preventDefault();
        event.stopPropagation();
      }}
    >
      <div className="frequency-picker-bar">
        {octaveButton(-1)}
        <span className="frequency-picker-readout" data-testid="frequency-picker-readout">
          {describe(hovered ?? active)}
        </span>
        {octaveButton(1)}
      </div>
      <div className="frequency-picker-keys" role="group" aria-label="Piano keyboard">
        {keys.map((pitch) => {
          const available = pitch >= low && pitch <= high;
          return (
            <button
              key={pitch}
              ref={pitch === active ? activeRef : undefined}
              type="button"
              className="frequency-picker-key"
              data-black={isBlackKey(pitch)}
              data-note={noteName(pitch)}
              data-nearest={pitch === (setPitch ?? marked)}
              aria-label={`${noteName(pitch)}, ${String(frequencyOfPitch(pitch))} Hz`}
              aria-pressed={pitch === setPitch}
              aria-current={pitch === (setPitch ?? marked)}
              title={available ? undefined : `${describe(pitch)} is outside the range of this control`}
              tabIndex={pitch === active ? 0 : -1}
              aria-disabled={!available}
              onPointerMove={() => setHovered(pitch)} // not enter: that also comes when the keys move under a resting pointer
              onPointerLeave={() => setHovered(null)}
              onClick={() => {
                if (available) void choose(pitch);
              }}
            >
              {pitch % OCTAVE === 0 ? noteName(pitch) : null}
            </button>
          );
        })}
      </div>
      {refusal === null ? (
        <div className="frequency-picker-hint">Enter sets, Esc restores</div>
      ) : (
        <div className="frequency-picker-hint" role="alert">
          {refusal}
        </div>
      )}
    </div>,
    document.body,
  );
}
