// Frame of every graphical device panel (T-163): gives the panel its device and parameters (PanelContext) and lists the
// parameters the panel does not show below it, so everything the generic list has stays within reach.
import type { DeviceParameter } from "@vibe-daw/schema";
import { type ReactNode, useMemo } from "react";
import { PanelContext, type PanelEnvironment } from "./panelContext";
import type { PanelDefinition } from "./panelRegistry";

export function GraphicalPanel({
  definition,
  parameters,
  row,
  client,
  device,
  trackId,
  clock,
  transport,
  canEdit,
  onError,
}: Omit<PanelEnvironment, "parameters"> & {
  definition: PanelDefinition;
  parameters: readonly DeviceParameter[];
  /** A parameter as the generic list shows it. */
  row: (parameter: DeviceParameter) => ReactNode;
}) {
  const panel = useMemo(
    () => ({
      client,
      device,
      trackId,
      parameters: new Map(parameters.map((parameter) => [parameter.id, parameter])),
      clock,
      transport,
      canEdit,
      onError,
    }),
    [client, device, trackId, parameters, clock, transport, canEdit, onError],
  );
  const complete = definition.parameterIds.every((id) => panel.parameters.has(id));
  const others = complete ? parameters.filter(({ id }) => !definition.parameterIds.includes(id)) : parameters;
  return (
    <>
      {complete ? (
        <PanelContext value={panel}>
          <definition.Panel />
        </PanelContext>
      ) : null}
      {others.map(row)}
    </>
  );
}
