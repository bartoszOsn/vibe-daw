// Panel of the built-in compressor (T-164, PRD 9.10): the curve from input to output level with a point at the
// threshold (sideways) and one at the right end for the ratio (up and down), the input level as a dot on the curve,
// and next to it the gain reduction of the last seconds.
import { useLayoutEffect, useState } from "react";
import { Graph, GraphCurve, GraphMarker } from "../Graph";
import {
  decibelAxis,
  decibelStep,
  factorStep,
  type GraphAxis,
  linearAxis,
  parameterScale,
  roundToStep,
} from "../graphAxis";
import { GraphPoint, type StepFunction } from "../GraphPoint";
import { LiveCanvas } from "../LiveCanvas";
import { usePanel, usePanelParameter } from "../panelContext";
import { PanelNumbers } from "../PanelNumbers";
import type { PanelDefinition } from "../panelRegistry";
import { type CompressorSettings, compressorOutputDb, ratioThrough } from "./compressorCurve";
import { InputDotDrawing, REDUCTION_SECONDS, ReductionDrawing } from "./liveLevels";
import "./compressorPanel.css";

/** From the lowest threshold to a little over full scale: there the curve ends, with the ratio's point. */
const inputAxis = decibelAxis(-60, 6, 12);
/** The output reaches as far above that as the make-up gain can lift it, in steps, so the graph seldom rescales. */
const outputAxes = [6, 18, 30].map((max) => decibelAxis(-60, max, 12));

const reductionAxes = [12, 24, 36, 60].map((range) => decibelAxis(-range, 0, range / 4));
const timeAxis = linearAxis(
  -REDUCTION_SECONDS,
  0,
  [4, 2].map((seconds) => ({ value: -seconds, label: `\u2212${String(seconds)} s` })),
);

const last = (axes: readonly GraphAxis[]): GraphAxis => axes[axes.length - 1] ?? inputAxis;

const outputAxisFor = (makeup: number): GraphAxis =>
  outputAxes.find(({ max }) => max >= inputAxis.max + makeup) ?? last(outputAxes);

/** The scale that holds the reduction of a sound at full scale. It follows the settings, not the sound, so it is
    steady while music plays. */
export function reductionAxisFor(settings: CompressorSettings): GraphAxis {
  const strongest = settings.makeup - compressorOutputDb(settings, 0);
  return reductionAxes.find(({ min }) => -min >= strongest) ?? last(reductionAxes);
}

const roundToTenth = (value: number): number => roundToStep(value, 0.1);
const ratioStep = factorStep(0.01);
/** Up is less compression, as for the point. */
const ratioPointStep: StepFunction = (from, direction, fine) =>
  ratioStep(from, direction === 1 ? -1 : 1, fine);

function CompressorPanel() {
  const { device } = usePanel();
  const threshold = usePanelParameter("threshold");
  const ratio = usePanelParameter("ratio");
  const attack = usePanelParameter("attack");
  const release = usePanelParameter("release");
  const makeup = usePanelParameter("makeup");
  const settings: CompressorSettings = {
    threshold: threshold.shown.value ?? 0,
    ratio: ratio.shown.value ?? 1,
    makeup: makeup.shown.value ?? 0,
  };
  const [dot] = useState(() => new InputDotDrawing());
  const [reduction] = useState(() => new ReductionDrawing());
  useLayoutEffect(() => dot.follow(settings));

  const outputAxis = outputAxisFor(settings.makeup);
  const ratioScale = {
    toPosition: (value: number): number =>
      outputAxis.toPosition(compressorOutputDb({ ...settings, ratio: value }, inputAxis.max)),
    toValue: (position: number): number =>
      ratioThrough(settings, inputAxis.max, outputAxis.toValue(position)),
  };
  const thresholdParameter = {
    control: threshold,
    scale: parameterScale(inputAxis, threshold.parameter, roundToTenth),
    step: decibelStep,
  };
  const ratioParameter = {
    control: ratio,
    scale: parameterScale(ratioScale, ratio.parameter, roundToTenth),
    step: ratioPointStep,
  };
  return (
    <div className="compressor-panel">
      <Graph label={`${device.name} curve`} x={inputAxis} y={outputAxis}>
        <GraphCurve valueAt={(input) => input} reference />
        <GraphMarker at={settings.threshold} />
        <GraphCurve
          valueAt={(input) => compressorOutputDb(settings, input)}
          fillFrom={outputAxis.min}
          testId={`compressor-curve-${device.id}`}
        />
        <LiveCanvas
          target={{ deviceId: device.id }}
          drawing={dot}
          className="graph-canvas compressor-dot"
          testId={`input-dot-${device.id}`}
        />
        <GraphPoint
          name="Threshold point"
          title="Threshold"
          mark="T"
          color="var(--color-accent)"
          x={thresholdParameter}
          y={compressorOutputDb(settings, settings.threshold)}
          wheel={thresholdParameter}
        />
        <GraphPoint
          name="Ratio point"
          title="Ratio"
          mark="R"
          color="var(--color-accent)"
          x={inputAxis.max}
          y={ratioParameter}
          wheel={ratioParameter}
        />
      </Graph>
      <Graph label={`${device.name} gain reduction`} x={timeAxis} y={reductionAxisFor(settings)}>
        <LiveCanvas
          target={{ deviceId: device.id }}
          drawing={reduction}
          className="graph-canvas compressor-reduction"
          testId={`gain-reduction-${device.id}`}
        />
      </Graph>
      <PanelNumbers controls={[threshold, ratio, attack, release, makeup]} />
    </div>
  );
}

export const compressorPanel: PanelDefinition = {
  pluginId: "compressor",
  parameterIds: ["threshold", "ratio", "attack", "release", "makeup"],
  width: 680,
  Panel: CompressorPanel,
};
