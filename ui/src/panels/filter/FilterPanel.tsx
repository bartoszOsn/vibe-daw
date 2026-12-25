// Panel of the built-in filter (T-164, PRD 9.10): the response curve over the live spectrum. Its one point stands on
// the curve at the cutoff, where the gain is the resonance: sideways it moves the cutoff, up and down the resonance.
import { Graph, GraphCurve } from "../Graph";
import { frequencyAxis, parameterScale, roundFrequency, semitoneStep } from "../graphAxis";
import { GraphPoint } from "../GraphPoint";
import { usePanel, usePanelParameter, useSampleRate } from "../panelContext";
import { PanelNumbers } from "../PanelNumbers";
import type { PanelDefinition } from "../panelRegistry";
import { SpectrumLayer } from "../SpectrumLayer";
import { filterGainAxis, resonanceScale, resonanceStep, roundResonance } from "./filterAxes";
import { filterResponseDb } from "./filterResponse";
import "./filterPanel.css";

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
      <Graph label={`${device.name} curve`} x={frequencyAxis} y={filterGainAxis}>
        <SpectrumLayer target={{ deviceId: device.id }} testId={`spectrum-${device.id}`} />
        <GraphCurve
          valueAt={(frequency) => filterResponseDb(settings, sampleRate, frequency)}
          fillFrom={filterGainAxis.min}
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
