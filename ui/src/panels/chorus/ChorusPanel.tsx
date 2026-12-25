// Panel of the built-in chorus (T-165, PRD 9.10): the delay of both channels over time, which is what makes the sound
// waver. The point on the second top of the left wave moves both values: up for more depth, to the left for a faster
// rate; the wheel turns the rate.
import { Graph, GraphCurve } from "../Graph";
import { factorStep, linearAxis, parameterScale, roundToStep } from "../graphAxis";
import { GraphPoint } from "../GraphPoint";
import { usePanel, usePanelParameter } from "../panelContext";
import { PanelNumbers } from "../PanelNumbers";
import type { PanelDefinition } from "../panelRegistry";
import { formatTime, timeAxis, useAxisLength } from "../timeAxis";
import { CurveKey, TimePanel } from "../TimePanel";
import { BASE_DELAY_MS, chorusDelayMs, type ChorusSettings, pointMs, rateOfPoint } from "./chorusWave";

const delayAxis = linearAxis(
  9,
  21,
  [10, 12.5, 15, 17.5, 20].map((value) => (value % 5 === 0 ? { value, label: String(value) } : { value })),
);
/** Room for two waves at least. */
const SHOWN_WAVES = 2;
const LENGTHS = [500, 1000, 2000, 5000, 10000, 20000, 40000];

/** Two decimals, as the numbers show. */
const round = (value: number): number => roundToStep(value, 0.01);
const rateStep = factorStep(0.01);
const depthStep = (from: number, steps: number, fine: boolean): number =>
  roundToStep(from + steps * (fine ? 0.01 : 0.1), 0.01);

function ChorusPanel() {
  const { device } = usePanel();
  const rate = usePanelParameter("rate");
  const depth = usePanelParameter("depth");
  const mix = usePanelParameter("mix");
  const settings: ChorusSettings = { rate: rate.shown.value ?? 1, depth: depth.shown.value ?? 0 };
  const waveMs = 1000 / settings.rate;
  const { length, onDrag } = useAxisLength(waveMs * SHOWN_WAVES, LENGTHS);
  const axis = timeAxis(length);
  // The slowest rate puts the point furthest to the right.
  const longest = timeAxis(pointMs(rate.parameter.minValue ?? 0.05));
  return (
    <TimePanel
      caption={
        <>
          <span>Delay in ms:</span>
          <CurveKey>left</CurveKey>
          <CurveKey second>right</CurveKey>
          <span>
            one wave <strong>{formatTime(waveMs)}</strong>
          </span>
        </>
      }
      graph={
        <Graph label={`${device.name} modulation`} x={axis} y={delayAxis}>
          <GraphCurve
            valueAt={(ms) => chorusDelayMs(settings, ms, true)}
            second
            testId={`chorus-right-${device.id}`}
          />
          <GraphCurve
            valueAt={(ms) => chorusDelayMs(settings, ms, false)}
            testId={`chorus-left-${device.id}`}
          />
          <GraphPoint
            name="Point"
            title=""
            mark=""
            color="var(--color-accent)"
            x={{
              control: rate,
              scale: parameterScale(
                {
                  toPosition: (value) => longest.toPosition(pointMs(value)),
                  toValue: (position) => rateOfPoint(longest.toValue(position)),
                },
                rate.parameter,
                round,
              ),
              reach: longest.max / length,
              // To the right is slower.
              step: (from, steps, fine) => rateStep(from, -steps, fine),
            }}
            y={{
              control: depth,
              scale: parameterScale(
                {
                  toPosition: (value) => delayAxis.toPosition(BASE_DELAY_MS + value),
                  toValue: (position) => delayAxis.toValue(position) - BASE_DELAY_MS,
                },
                depth.parameter,
                round,
              ),
              step: depthStep,
            }}
            wheel={{ control: rate, step: rateStep }}
            onDrag={onDrag}
          />
        </Graph>
      }
      numbers={<PanelNumbers controls={[rate, depth, mix]} />}
    />
  );
}

export const chorusPanel: PanelDefinition = {
  pluginId: "chorus",
  parameterIds: ["rate", "depth", "mix"],
  width: 540,
  Panel: ChorusPanel,
};
