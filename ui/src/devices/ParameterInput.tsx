// The control that fits a parameter's type (T-126 `type`, T-161): a dropdown for a choice, a switch for on/off, else a
// slider with its number inside. Used by the generic parameter list and by the numbers of the graphical panels.
import { ChoiceControl, ToggleControl } from "../controls/OptionControls";
import { ValueSlider } from "../controls/ValueControl";
import type { ParameterControl } from "./useParameterControl";

export function ParameterInput({ control }: { control: ParameterControl }) {
  const { parameter, shown, defaultValue, change, restoreDefault, common, numberProps } = control;
  const { choices } = parameter;
  if (choices === undefined || choices.length < 2) return <ValueSlider {...numberProps} />;
  const last = choices.length - 1;
  const selected = Math.round(shown.normalized * last);
  const title = `${parameter.name}: ${choices[selected] ?? ""}${defaultValue === null ? "" : ". Delete for the default"}`;
  return parameter.type === "toggle" ? (
    <ToggleControl
      {...common}
      title={title}
      on={selected === last}
      text={choices[selected] ?? ""}
      onToggle={(on) => change(on ? 1 : 0)}
      onReset={restoreDefault}
    />
  ) : (
    <ChoiceControl
      {...common}
      title={title}
      options={choices}
      selected={selected}
      onSelect={(index) => change(index / last)}
      onReset={restoreDefault}
    />
  );
}
