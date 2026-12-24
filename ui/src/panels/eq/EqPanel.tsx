// Panel of the built-in EQ (T-163, PRD 9.10): the response curve with one point per band over the live spectrum, and
// the numbers of all bands next to it.
import type { ParameterControl } from "../../devices/useParameterControl";
import { ParameterInput } from "../../devices/ParameterInput";
import { Graph, GraphCurve } from "../Graph";
import { GraphPoint, PointName } from "../GraphPoint";
import { decibelAxis, frequencyAxis, parameterScale, roundFrequency, roundToStep } from "../graphAxis";
import { responseDb } from "../biquad";
import { usePanel, usePanelParameter, useSampleRate } from "../panelContext";
import type { PanelDefinition } from "../panelRegistry";
import { SpectrumLayer } from "../SpectrumLayer";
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

const semitone = (from: number, direction: 1 | -1, fine: boolean): number =>
  roundFrequency(from * 2 ** (direction / (fine ? 120 : 12)));
const gainStep = (from: number, direction: 1 | -1, fine: boolean): number =>
  roundToStep(from + direction * (fine ? 0.1 : 0.5), 0.1);
const roundGain = (value: number): number => roundToStep(value, 0.1);
/** A wheel notch is an eighth of a doubling: about 9 %. */
const qStep = (from: number, direction: 1 | -1, fine: boolean): number =>
  roundToStep(from * 2 ** (direction / (fine ? 40 : 8)), 0.001);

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
  const { device } = usePanel();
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
    <div className="eq-panel" data-bypassed={device.bypassed}>
      <Graph label={`${device.name} curve`} x={frequencyAxis} y={gainAxis}>
        <SpectrumLayer target={{ deviceId: device.id }} testId={`spectrum-${device.id}`} />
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
                step: semitone,
              }}
              y={{
                control: gain,
                scale: parameterScale(gainAxis, gain.parameter, roundGain),
                step: gainStep,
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
