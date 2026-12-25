// Panel of the built-in filter (T-164, PRD 9.10): the response curve over the live spectrum. Its one point stands on
// the curve at the cutoff, where the gain is the resonance: sideways it moves the cutoff, up and down the resonance.
import { Graph, GraphCurve } from "../Graph";
import {
  decibelAxis,
  factorStep,
  frequencyAxis,
  parameterScale,
  roundFrequency,
  roundToStep,
  semitoneStep,
} from "../graphAxis";
import { GraphPoint } from "../GraphPoint";
import { usePanel, usePanelParameter, useSampleRate } from "../panelContext";
import { PanelNumbers } from "../PanelNumbers";
import type { PanelDefinition } from "../panelRegistry";
import { SpectrumLayer } from "../SpectrumLayer";
import { dbToResonance, filterResponseDb, resonanceToDb } from "./filterResponse";
import "./filterPanel.css";

/** The resonance reaches from -6 to +20 dB; below, two and a half octaves of the slope. */
const gainAxis = decibelAxis(-32, 24, 12, true);

/** Resonance (a factor) to its height on the gain axis. */
const resonanceScale = {
  toPosition: (resonance: number): number => gainAxis.toPosition(resonanceToDb(resonance)),
  toValue: (position: number): number => dbToResonance(gainAxis.toValue(position)),
};
const roundResonance = (value: number): number => roundToStep(value, 0.001);
const resonanceStep = factorStep(0.001);

function FilterPanel() {
  const { device } = usePanel();
  const sampleRate = useSampleRate();
  const mode = usePanelParameter("mode");
  const cutoff = usePanelParameter("cutoff");
  const resonance = usePanelParameter("resonance");
  const settings = {
    highPass: mode.shown.normalized >= 0.5,
    cutoff: cutoff.shown.value ?? 1000,
    resonance: resonance.shown.value ?? 1,
  };
  const resonanceParameter = {
    control: resonance,
    scale: parameterScale(resonanceScale, resonance.parameter, roundResonance),
    step: resonanceStep,
    label: "Q",
  };
  return (
    <div className="filter-panel">
      <Graph label={`${device.name} curve`} x={frequencyAxis} y={gainAxis}>
        <SpectrumLayer target={{ deviceId: device.id }} testId={`spectrum-${device.id}`} />
        <GraphCurve
          valueAt={(frequency) => filterResponseDb(settings, sampleRate, frequency)}
          fillFrom={gainAxis.min}
          testId={`filter-curve-${device.id}`}
        />
        <GraphPoint
          name="Point"
          title=""
          mark=""
          color="var(--color-accent)"
          x={{
            control: cutoff,
            scale: parameterScale(frequencyAxis, cutoff.parameter, roundFrequency),
            step: semitoneStep,
          }}
          y={resonanceParameter}
          wheel={resonanceParameter}
        />
      </Graph>
      <PanelNumbers controls={[mode, cutoff, resonance]} />
    </div>
  );
}

export const filterPanel: PanelDefinition = {
  pluginId: "filter",
  parameterIds: ["mode", "cutoff", "resonance"],
  width: 540,
  Panel: FilterPanel,
};
