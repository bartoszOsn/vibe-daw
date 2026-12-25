// The control that fits a parameter's type (T-126 `type`, T-161): a dropdown for a choice, a switch for on/off, else a
// slider with its number inside. Used by the generic parameter list and by the numbers of the graphical panels.
import { ChoiceControl, ToggleControl } from "../controls/OptionControls";
import { ValueSlider } from "../controls/ValueControl";
import { narrowNumber } from "./parameterModel";
import type { ParameterControl } from "./useParameterControl";

export function ParameterInput({
  control,
  hideUnit = false,
}: {
  control: ParameterControl;
  /** For a narrow number whose unit stands next to it, e.g. over its column (T-167). The text field, the title and a
      screen reader still give the full text. */
  hideUnit?: boolean;
}) {
  const { parameter, shown, defaultValue, change, restoreDefault, common, numberProps } = control;
  const { choices } = parameter;
  if (choices === undefined || choices.length < 2) {
    return hideUnit ? (
      <ValueSlider {...numberProps} numberText={narrowNumber(shown.text, parameter.unit)} />
    ) : (
      <ValueSlider {...numberProps} />
    );
  }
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

/** A parameter in a row: its name and the control that fits its type (T-126 `type`, T-161). */
export function NamedParameter({
  control,
  name = control.parameter.name,
  unused,
}: {
  control: ParameterControl;
  /** Shorter than the parameter's own name, where a part of that stands next to it (T-169). The title has all of it. */
  name?: string;
  /** Why the parameter has no effect at the moment (T-165); absent if it has. */
  unused?: string | undefined;
}) {
  const { parameter, defaultValue, restoreDefault } = control;
  const unit = parameter.unit === "" ? "" : ` (${parameter.unit})`;
  return (
    <div
      className="device-parameter"
      data-parameter-type={parameter.type}
      data-unused={unused === undefined ? undefined : true}
      title={unused}
    >
      <span
        className="device-parameter-name"
        title={`${parameter.name}${unit}${defaultValue === null ? "" : ". Double-click for the default"}${unused === undefined ? "" : `. ${unused}`}`}
        onDoubleClick={restoreDefault}
      >
        {name}
      </span>
      <ParameterInput control={control} />
    </div>
  );
}
