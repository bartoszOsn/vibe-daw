// T-163: what the body of a device shows for each combination of parameters and graphical panel.
import type { Device, DeviceParameter } from "@vibe-daw/schema";
import { createElement } from "react";
import { renderToStaticMarkup } from "react-dom/server";
import { beforeEach, describe, expect, it, vi } from "vitest";
import { DevicePanel } from "../src/devices/DevicePanel";
import type { EngineClient } from "../src/engine/rpcClient";
import type { PanelDefinition } from "../src/panels/panelRegistry";
import type { TransportStore } from "../src/transport/transportStore";

const state = vi.hoisted(() => ({
  parameters: null as DeviceParameter[] | null,
  definition: null as PanelDefinition | null,
}));
vi.mock("../src/devices/useDeviceParameters", () => ({
  useDeviceParameters: () => ({ parameters: state.parameters, clock: null }),
  useDevicePresets: () => [],
}));
vi.mock("../src/panels/panelRegistry", () => ({ panelDefinitionOf: () => state.definition }));

const panel = (parameterIds: string[]): PanelDefinition => ({
  pluginId: "sampler",
  parameterIds,
  width: 300,
  Panel: () => createElement("p", null, "the graph"),
});

const render = (): string =>
  renderToStaticMarkup(
    createElement(DevicePanel, {
      client: {} as EngineClient,
      device: { id: "7", name: "Sampler", kind: "builtin", pluginId: "sampler" } as Device,
      trackId: "3",
      canEdit: true,
      editors: { available: () => false, open: () => Promise.resolve() },
      transport: {} as TransportStore,
      onError: () => undefined,
    }),
  );

describe("T-163 a device without parameters", () => {
  beforeEach(() => {
    state.parameters = [];
    state.definition = null;
  });

  it("shows its graphical panel", () => {
    state.definition = panel([]);
    expect(render()).toContain("the graph");
    expect(render()).not.toContain("No parameters");
  });

  it("says so if it has no panel, or a panel that needs parameters", () => {
    expect(render()).toContain("No parameters");
    state.definition = panel(["gain"]);
    expect(render()).toContain("No parameters");
    expect(render()).not.toContain("the graph");
  });

  it("shows nothing yet while the parameters are loading", () => {
    state.parameters = null;
    state.definition = panel([]);
    expect(render()).not.toContain("the graph");
    expect(render()).not.toContain("No parameters");
  });
});
