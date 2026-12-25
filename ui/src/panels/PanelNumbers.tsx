// The numbers of a panel in rows, as the generic parameter list shows them (T-164). The EQ has a table of its own.
import { NamedParameter } from "../devices/ParameterInput";
import type { ParameterControl } from "../devices/useParameterControl";

export function PanelNumbers({ controls }: { controls: readonly ParameterControl[] }) {
  return (
    <div className="panel-numbers">
      {controls.map((control) => (
        <NamedParameter key={control.parameter.id} control={control} />
      ))}
    </div>
  );
}
