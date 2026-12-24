// Controls for values that are not numbers (T-161): a dropdown for a choice and a switch for on/off. Every change is
// one command; Delete or Backspace restores the default (a double-click would first open the list or flip the
// switch twice).
import type { KeyboardEvent as ReactKeyboardEvent } from "react";
import "./controls.css";
import { isResetKey } from "./sliderKeys";

interface OptionControlProps {
  /** Accessible name. */
  label: string;
  enabled: boolean;
  title: string;
  testId: string;
  /** Restores the default. */
  onReset: () => void;
}

function resetOnDelete(onReset: () => void) {
  return (event: ReactKeyboardEvent): void => {
    if (!isResetKey(event)) return;
    event.preventDefault();
    event.stopPropagation();
    onReset();
  };
}

export function ChoiceControl({
  label,
  enabled,
  title,
  testId,
  onReset,
  options,
  selected,
  onSelect,
}: OptionControlProps & {
  options: readonly string[];
  /** Index of the current option. */
  selected: number;
  onSelect: (index: number) => void;
}) {
  return (
    <select
      className="choice-control"
      aria-label={label}
      aria-keyshortcuts="Delete"
      title={title}
      data-testid={testId}
      disabled={!enabled}
      value={selected}
      onChange={(event) => onSelect(Number(event.currentTarget.value))}
      onKeyDown={resetOnDelete(onReset)}
    >
      {options.map((option, index) => (
        <option key={index} value={index}>
          {option}
        </option>
      ))}
    </select>
  );
}

export function ToggleControl({
  label,
  enabled,
  title,
  testId,
  onReset,
  on,
  text,
  onToggle,
}: OptionControlProps & {
  on: boolean;
  /** The state in the device's own words, e.g. "On" or "Yes". */
  text: string;
  onToggle: (on: boolean) => void;
}) {
  return (
    <button
      type="button"
      className="toggle-control"
      role="switch"
      aria-checked={on}
      aria-label={label}
      aria-keyshortcuts="Delete"
      title={title}
      data-testid={testId}
      disabled={!enabled}
      onClick={() => onToggle(!on)}
      onKeyDown={resetOnDelete(onReset)}
    >
      <span className="toggle-control-track" aria-hidden="true" />
      <span className="toggle-control-text">{text}</span>
    </button>
  );
}
