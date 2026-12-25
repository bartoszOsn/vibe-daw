// The numbers of a panel in rows, as the generic parameter list shows them (T-164). The EQ has a table of its own.
import { NamedParameter } from "../devices/ParameterInput";
import type { ParameterControl } from "../devices/useParameterControl";

export function PanelNumbers({
  controls,
  unused,
}: {
  controls: readonly ParameterControl[];
  /** One that has no effect at the moment, and why: dimmed, but it can still be set (T-165). */
  unused?: { control: ParameterControl; reason: string };
}) {
  return (
    <div className="panel-numbers">
      {controls.map((control) => (
        <NamedParameter
          key={control.parameter.id}
          control={control}
          unused={control === unused?.control ? unused.reason : undefined}
        />
      ))}
    </div>
  );
}
