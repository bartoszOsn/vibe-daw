// The slider and the knob used for every number in the UI (T-161): device parameters, faders, pans and sends, and
// the numbers of the graphical device panels. The rules are the same everywhere and live here:
// - drag: live, one undo step; Shift = ten times finer, also when pressed or released during the drag
// - click on the number (or Enter): a text field; Escape cancels
// - double-click, Delete or Backspace: the default
// - arrow keys (Shift = fine), Page Up / Page Down, Home / End: one undo step per key press
// - keys and the wheel do nothing while the mouse button is held
// - a frequency: a button that opens a piano keyboard (FrequencyPicker, T-162)
// The caller owns the value (see usePendingValue) and sends the commands. Changes from the engine show up at once,
// except while the caller previews a drag.
import {
  type CSSProperties,
  type KeyboardEvent as ReactKeyboardEvent,
  type MouseEvent as ReactMouseEvent,
  type PointerEvent as ReactPointerEvent,
  type ReactNode,
  useRef,
  useState,
} from "react";
import "./controls.css";
import { type FrequencyChoice, FrequencyPicker } from "./FrequencyPicker";
import { NumberField, type TextHandler } from "./NumberField";
import { isResetKey, type KeyRange, sliderKeyValue } from "./sliderKeys";
import { useKeysInTurn } from "./useKeysInTurn";
import { useValueDrag, type ValueDragOptions } from "./useValueDrag";
import { useWheelGesture, type WheelOptions } from "./useWheelGesture";

export interface ValueControlProps extends Omit<ValueDragOptions, "axis"> {
  /** Accessible name, e.g. "Bass volume". */
  label: string;
  /** The shown number with its unit; also what the text field starts with. */
  text: string;
  /** True while `value` is known to be old, because the engine has not converted the newest change yet: keys wait. */
  outdated?: boolean;
  /** Spoken value if it differs from `text`. */
  spokenText?: string;
  title: string;
  testId: string;
  /** Range and steps of the keyboard; its min and max are also the reported range. */
  keys: KeyRange;
  /** Adjusts a value reached by a key (rounding, snapping). */
  keyValue?: (next: number, from: number) => number;
  /** Restores the default (does nothing if there is none, or if it is shown already). */
  onReset: () => void;
  onText: TextHandler;
  onRefused: (message: string) => void;
  wheelStep?: WheelOptions["step"];
  /** Only for a frequency in Hz: offers the keyboard. */
  frequency?: FrequencyChoice | undefined;
}

/** Why a typed value was not set while the control is disabled. */
const NOT_CONNECTED = "Not connected to the engine, so the value was not set.";

const NUMBER_CLASS = "value-number";

function useValueControl(props: ValueControlProps, axis: "x" | "y", numberShown: boolean) {
  const { value, enabled, keys, keyValue, onReset, preview, commit, live } = props;
  const sliderRef = useRef<HTMLDivElement>(null);
  const [editing, setEditing] = useState(false);
  const drag = useValueDrag({ ...props, axis }, sliderRef, (pressed) => {
    // A knob without a number shows it only in the field, so a click on the knob opens it.
    if (!numberShown || (pressed instanceof Element && pressed.closest(`.${NUMBER_CLASS}`) !== null)) {
      setEditing(true);
    }
  });
  const finishWheel = useWheelGesture(sliderRef, {
    value,
    enabled,
    step: props.wheelStep,
    preview,
    commit,
    live,
    dragging: drag.dragging,
  });

  const valueKeys = useKeysInTurn(props.outdated === true, (event) => {
    if (!enabled || drag.dragging()) return; // the release would overwrite it (T-163)
    const from = finishWheel() ?? value;
    if (event.key === "Enter") {
      if (!event.repeat) setEditing(true);
    } else if (isResetKey(event)) {
      onReset();
    } else {
      const target = sliderKeyValue(event, from, keys) ?? from;
      const next = keyValue === undefined ? target : keyValue(target, from);
      if (next !== from) commit(next); // nothing is sent for no change
    }
  });

  const pointerProps = {
    ...drag.handlers,
    onPointerDown: (event: ReactPointerEvent<HTMLElement>) => {
      drag.onPointerDown(event, [finishWheel() ?? value]);
    },
    onDoubleClick: (event: ReactMouseEvent) => {
      event.stopPropagation();
      finishWheel();
      onReset();
    },
  };
  const sliderProps = {
    ref: sliderRef,
    role: "slider",
    tabIndex: enabled ? 0 : -1,
    "aria-label": props.label,
    "aria-valuemin": keys.min,
    "aria-valuemax": keys.max,
    "aria-valuenow": value,
    "aria-valuetext": props.spokenText ?? props.text,
    "aria-disabled": !enabled,
    "aria-keyshortcuts": "Enter Delete",
    "data-testid": props.testId,
    title: props.title,
    ...pointerProps,
    onBlur: valueKeys.onBlur,
    onKeyDown: (event: ReactKeyboardEvent) => {
      if (!enabled || valueKeys.holdShortcut(event)) return;
      const plain = !event.ctrlKey && !event.metaKey && !event.altKey && !event.shiftKey;
      const opens = plain && event.key === "Enter";
      // Other keys (Shift for a finer wheel, shortcuts) leave a wheel gesture alone.
      if (!opens && !isResetKey(event) && sliderKeyValue(event, value, keys) === null) return;
      event.preventDefault();
      event.stopPropagation();
      valueKeys.onKey(event);
    },
  };
  const field = editing ? (
    <NumberField
      label={props.label}
      initial={props.text}
      // Checked here for every control: a disabled one sends nothing, and the typed text must not be lost silently.
      onText={(text) => (enabled ? props.onText(text) : Promise.resolve(NOT_CONNECTED))}
      onRefused={props.onRefused}
      onReset={onReset}
      onClose={(restoreFocus) => {
        setEditing(false);
        if (restoreFocus) sliderRef.current?.focus();
      }}
    />
  ) : null;
  const picker =
    props.frequency === undefined ? null : (
      <FrequencyPicker
        label={props.label}
        value={value}
        frequency={props.frequency}
        enabled={enabled}
        onRefused={props.onRefused}
        onOpen={() => void finishWheel()}
      />
    );
  return { sliderProps, pointerProps, field, picker };
}

/** Keeps the control inside a track header or a device from starting the gestures of its surroundings. */
function ControlFrame({ className, children }: { className: string; children: ReactNode }) {
  const stop = (event: { stopPropagation(): void }): void => event.stopPropagation();
  return (
    <div className={className} onPointerDown={stop} onPointerUp={stop} onDoubleClick={stop}>
      {children}
    </div>
  );
}

/** A horizontal slider with its number inside. */
export function ValueSlider({
  numberText,
  ...props
}: ValueControlProps & {
  /** Shorter number for a narrow place (without the unit). */
  numberText?: string;
}) {
  const { sliderProps, field, picker } = useValueControl(props, "x", true);
  const fill = `${String(props.scale.toPosition(props.value) * 100)}%`;
  return (
    <ControlFrame className="value-slider-frame">
      <div className="value-slider" style={{ "--value-fill": fill } as CSSProperties} {...sliderProps}>
        <span className={NUMBER_CLASS}>{numberText ?? props.text}</span>
      </div>
      {picker}
      {field}
    </ControlFrame>
  );
}

/** Knob geometry: the value turns ±135° around the top; angles in degrees clockwise from the top. */
const KNOB_SWEEP_DEG = 135;
const KNOB_RADIUS = 7;

function arcPoint(position: number): { x: string; y: string } {
  const angle = ((position * 2 - 1) * KNOB_SWEEP_DEG * Math.PI) / 180;
  return {
    x: (9 + KNOB_RADIUS * Math.sin(angle)).toFixed(3),
    y: (9 - KNOB_RADIUS * Math.cos(angle)).toFixed(3),
  };
}

function arcPath(from: number, to: number): string {
  const [low, high] = from < to ? [from, to] : [to, from];
  const [start, end] = [arcPoint(low), arcPoint(high)];
  const large = (high - low) * 2 * KNOB_SWEEP_DEG > 180 ? 1 : 0;
  const radius = String(KNOB_RADIUS);
  return `M ${start.x} ${start.y} A ${radius} ${radius} 0 ${String(large)} 1 ${end.x} ${end.y}`;
}

/**
 * A knob, turned by dragging up and down. `origin` is the position the value arc starts from (0.5 for a pan).
 * With `showNumber` its number stands next to it and follows the same rules; without, a click on the knob opens
 * the field.
 */
export function ValueKnob({
  origin,
  showNumber,
  numberText,
  ...props
}: ValueControlProps & {
  origin: number;
  showNumber: boolean;
  /** Shorter number for a narrow place (without the unit). */
  numberText?: string;
}) {
  const { sliderProps, pointerProps, field, picker } = useValueControl(props, "y", showNumber);
  const position = props.scale.toPosition(props.value);
  const pointer = arcPoint(position);
  return (
    <ControlFrame className="value-knob-frame">
      <div className="value-knob" {...sliderProps}>
        <svg viewBox="0 0 18 18" width="18" height="18" aria-hidden="true">
          <path className="value-knob-track" d={arcPath(0, 1)} />
          {position === origin ? null : <path className="value-knob-arc" d={arcPath(origin, position)} />}
          <line className="value-knob-pointer" x1="9" y1="9" x2={pointer.x} y2={pointer.y} />
        </svg>
      </div>
      {showNumber ? (
        <span className={NUMBER_CLASS} aria-hidden="true" data-disabled={!props.enabled} {...pointerProps}>
          {numberText ?? props.text}
        </span>
      ) : null}
      {picker}
      {field}
    </ControlFrame>
  );
}
