// Panel of the built-in reverb (T-165, PRD 9.10): how the reverb dies away, for low frequencies (filled) and for high
// ones (white). The size makes both longer, the damping only the high ones shorter. The point S stands where the low ones
// have fallen by 60 dB, the usual measure of a reverb's length, and moves the size sideways; D stands on the curve of the
// high ones at -30 dB and moves the damping, to the left for more.
import { Graph, GraphCurve } from "../Graph";
import { decibelAxis, linearAxis, parameterScale, percentStep, roundToStep } from "../graphAxis";
import { GraphPoint } from "../GraphPoint";
import { usePanel, usePanelParameter, useSampleRate } from "../panelContext";
import { PanelNumbers } from "../PanelNumbers";
import type { PanelDefinition } from "../panelRegistry";
import { formatTime, timeAxis, useAxisLength } from "../timeAxis";
import { CurveKey, TimePanel } from "../TimePanel";
import { decayDb, decayMs, HIGH_HZ, LOW_HZ, type ReverbSettings, sizeFor } from "./reverbDecay";

const levelAxis = decibelAxis(-72, 0, 12);
const LENGTHS = [1000, 1500, 2000, 3000, 5000, 8000, 14000];
/** Where the points stand. */
const SIZE_DB = -60;
const DAMPING_DB = -30;
/** The width of the graph is the whole range, to the left for more: at high sample rates and small sizes the damping
    hardly moves the curve, and a pixel along it would be many percent. */
const dampingScale = linearAxis(100, 0);

/** To three digits: the drawing is not more exact. */
const formatLength = (ms: number): string => formatTime(Number(ms.toPrecision(3)));
const roundPercent = (value: number): number => roundToStep(value, 1);

function ReverbPanel() {
  const { device } = usePanel();
  const sampleRate = useSampleRate();
  const size = usePanelParameter("size");
  const damping = usePanelParameter("damping");
  const width = usePanelParameter("width");
  const mix = usePanelParameter("mix");
  const settings: ReverbSettings = { size: size.shown.value ?? 50, damping: damping.shown.value ?? 50 };
  const lowMs = decayMs(settings, LOW_HZ, sampleRate, SIZE_DB);
  const { length, onDrag } = useAxisLength(lowMs * 1.05, LENGTHS);
  const axis = timeAxis(length);
  // The low frequencies fall fastest at size 0 and slowest at 100, whose time is the end of the drag's way.
  const longest = timeAxis(decayMs({ ...settings, size: 100 }, LOW_HZ, sampleRate, SIZE_DB));
  const sizeParameter = {
    control: size,
    scale: parameterScale(
      {
        toPosition: (value) =>
          longest.toPosition(decayMs({ ...settings, size: value }, LOW_HZ, sampleRate, SIZE_DB)),
        toValue: (position) => sizeFor(settings.damping, sampleRate, SIZE_DB, longest.toValue(position)),
      },
      size.parameter,
      roundPercent,
    ),
    reach: longest.max / length,
    step: percentStep,
  };
  const dampingParameter = {
    control: damping,
    scale: parameterScale(dampingScale, damping.parameter, roundPercent),
    at: decayMs(settings, HIGH_HZ, sampleRate, DAMPING_DB),
    step: percentStep,
  };
  return (
    <TimePanel
      caption={
        <>
          <span>Time to {"\u2212"}60 dB:</span>
          <CurveKey>
            low <strong>{formatLength(lowMs)}</strong>
          </CurveKey>
          <CurveKey second>
            {HIGH_HZ / 1000} kHz{" "}
            <strong>{formatLength(decayMs(settings, HIGH_HZ, sampleRate, SIZE_DB))}</strong>
          </CurveKey>
        </>
      }
      graph={
        <Graph label={`${device.name} decay`} x={axis} y={levelAxis}>
          <GraphCurve
            valueAt={(ms) => decayDb(settings, LOW_HZ, sampleRate, ms)}
            fillFrom={levelAxis.min}
            testId={`reverb-low-${device.id}`}
          />
          <GraphCurve
            valueAt={(ms) => decayDb(settings, HIGH_HZ, sampleRate, ms)}
            second
            testId={`reverb-high-${device.id}`}
          />
          <GraphPoint
            name="Size point"
            title="Size"
            mark="S"
            color="var(--color-accent)"
            x={sizeParameter}
            y={SIZE_DB}
            wheel={sizeParameter}
            onDrag={onDrag}
          />
          <GraphPoint
            name="Damping point"
            title="Damping"
            mark="D"
            color="var(--color-text-strong)"
            x={dampingParameter}
            y={DAMPING_DB}
            wheel={dampingParameter}
          />
        </Graph>
      }
      numbers={<PanelNumbers controls={[size, damping, width, mix]} />}
    />
  );
}

export const reverbPanel: PanelDefinition = {
  pluginId: "reverb",
  parameterIds: ["size", "damping", "width", "mix"],
  width: 540,
  Panel: ReverbPanel,
};
