// Panel of the built-in EQ (T-163, PRD 9.10): the response curve with one point per band over the live spectrum, and
// the numbers of all bands next to it. T-166: the spectrum of another track, and where the two hide each other.
import type { ParameterControl } from "../../devices/useParameterControl";
import { ParameterInput } from "../../devices/ParameterInput";
import { Graph, GraphCurve } from "../Graph";
import { GraphPoint, PointName } from "../GraphPoint";
import {
  decibelAxis,
  decibelStep,
  factorStep,
  frequencyAxis,
  parameterScale,
  roundFrequency,
  roundToStep,
  semitoneStep,
} from "../graphAxis";
import { responseDb } from "../biquad";
import { usePanel, usePanelParameter, useSampleRate } from "../panelContext";
import type { PanelDefinition } from "../panelRegistry";
import { compareWith } from "./comparison";
import { useComparison } from "./comparisonChoice";
import { ComparisonControl, ComparisonLayer } from "./ComparisonLayer";
import { type EqBand, type EqBandId, eqFilters } from "./eqResponse";
import "./eqPanel.css";

const BANDS: readonly { id: EqBandId; name: string; mark: string; color: string }[] = [
  { id: "lowShelf", name: "Low shelf", mark: "1", color: "var(--track-palette-0)" },
  { id: "mid1", name: "Mid 1", mark: "2", color: "var(--track-palette-2)" },
  { id: "mid2", name: "Mid 2", mark: "3", color: "var(--track-palette-3)" },
  { id: "highShelf", name: "High shelf", mark: "4", color: "var(--track-palette-5)" },
];

/** The bands reach +-20 dB; the rest is room for the points at the limits. */
const gainAxis = decibelAxis(-23, 23, 10, true);

const qStep = factorStep(0.001);
const roundGain = (value: number): number => roundToStep(value, 0.1);

interface BandControls {
  frequency: ParameterControl;
  gain: ParameterControl;
  q: ParameterControl;
}

function useBand(id: EqBandId): BandControls {
  return {
    frequency: usePanelParameter(`${id}Freq`),
    gain: usePanelParameter(`${id}Gain`),
    q: usePanelParameter(`${id}Q`),
  };
}

const settingsOf = ({ frequency, gain, q }: BandControls): EqBand => ({
  frequency: frequency.shown.value ?? 1000,
  gain: gain.shown.value ?? 0,
  q: q.shown.value ?? 1,
});

function EqPanel() {
  const { device, trackId } = usePanel();
  const comparison = useComparison(trackId);
  const compared = compareWith(comparison.tracks, trackId, comparison.otherId);
  const sampleRate = useSampleRate();
  const bands: Record<EqBandId, BandControls> = {
    lowShelf: useBand("lowShelf"),
    mid1: useBand("mid1"),
    mid2: useBand("mid2"),
    highShelf: useBand("highShelf"),
  };
  const filters = eqFilters(
    {
      lowShelf: settingsOf(bands.lowShelf),
      mid1: settingsOf(bands.mid1),
      mid2: settingsOf(bands.mid2),
      highShelf: settingsOf(bands.highShelf),
    },
    sampleRate,
  );
  return (
    <div className="eq-panel">
      <Graph label={`${device.name} curve`} x={frequencyAxis} y={gainAxis}>
        <ComparisonLayer deviceId={device.id} trackId={trackId} compared={compared} />
        <GraphCurve
          valueAt={(frequency) => responseDb(filters, sampleRate, frequency)}
          fillFrom={0}
          testId={`eq-curve-${device.id}`}
        />
        {BANDS.map(({ id, name, mark, color }) => {
          const { frequency, gain, q } = bands[id];
          return (
            <GraphPoint
              key={id}
              name={name}
              mark={mark}
              color={color}
              x={{
                control: frequency,
                scale: parameterScale(frequencyAxis, frequency.parameter, roundFrequency),
                step: semitoneStep,
              }}
              y={{
                control: gain,
                scale: parameterScale(gainAxis, gain.parameter, roundGain),
                step: decibelStep,
              }}
              wheel={{ control: q, step: qStep, label: "Q" }}
            />
          );
        })}
      </Graph>
      <div className="eq-numbers">
        <span className="eq-numbers-head" aria-hidden="true" />
        <span className="eq-numbers-head">Freq</span>
        <span className="eq-numbers-head">Gain</span>
        <span className="eq-numbers-head">Q</span>
        {BANDS.map(({ id, name, color }) => {
          const { frequency, gain, q } = bands[id];
          return (
            <div className="eq-numbers-band" key={id}>
              <PointName name={name} color={color} controls={[frequency, gain, q]} />
              <ParameterInput control={frequency} />
              <ParameterInput control={gain} />
              <ParameterInput control={q} />
            </div>
          );
        })}
        <ComparisonControl deviceName={device.name} deviceId={device.id} trackId={trackId} {...comparison} />
      </div>
    </div>
  );
}

export const eqPanel: PanelDefinition = {
  pluginId: "eq",
  parameterIds: BANDS.flatMap(({ id }) => [`${id}Freq`, `${id}Gain`, `${id}Q`]),
  width: 656,
  Panel: EqPanel,
};
