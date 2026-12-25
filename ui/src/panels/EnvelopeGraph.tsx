// The graph of one or more envelopes with attack, decay, sustain and release (T-167; also meant for the sampler). The
// points belong to the selected envelope, the others are only drawn. Attack, decay and release follow the pointer
// sideways, sustain up and down: A changes the attack, D the decay and the sustain, S only the sustain, R the release.
import type { ParameterControl } from "../devices/useParameterControl";
import { drawnLevel, type EnvelopeSettings, stageEnds, stageMs, stageWidth } from "./envelopeShape";
import { Graph, GraphCurve } from "./Graph";
import { factorStep, linearAxis, parameterScale, percentStep, roundToStep } from "./graphAxis";
import { GraphPoint, type PointParameter } from "./GraphPoint";

export interface EnvelopeControls {
  /** Name within the device, e.g. "Amp envelope"; "" if there is only one. */
  name: string;
  attack: ParameterControl;
  decay: ParameterControl;
  /** In %. */
  sustain: ParameterControl;
  release: ParameterControl;
}

const levelAxis = linearAxis(0, 100, [
  { value: 0, label: "0" },
  { value: 50, label: "50" },
  { value: 100, label: "100" },
]);

/** A tenth of a millisecond, as the numbers show; three digits from 100 ms on. */
const roundTime = (ms: number): number => (ms < 100 ? roundToStep(ms, 0.1) : Number(ms.toPrecision(3)));
const timeStep = factorStep(0.1);
const roundPercent = (value: number): number => roundToStep(value, 1);

const settingsOf = ({ attack, decay, sustain, release }: EnvelopeControls): EnvelopeSettings => ({
  attack: attack.shown.value ?? 1,
  decay: decay.shown.value ?? 1,
  sustain: (sustain.shown.value ?? 0) / 100,
  release: release.shown.value ?? 1,
});

/** A time whose stage starts at `start`, a part of the graph's width. */
const timeParameter = (control: ParameterControl, label: string, start: number): PointParameter => ({
  control,
  label,
  scale: parameterScale(
    {
      toPosition: (ms) => start + stageWidth(ms),
      toValue: (position) => stageMs(Math.max(0, position - start)),
    },
    control.parameter,
    roundTime,
  ),
  step: timeStep,
});

export function EnvelopeGraph({
  label,
  envelopes,
  selected = 0,
  testId,
}: {
  label: string;
  /** The first is orange, the second white. */
  envelopes: readonly EnvelopeControls[];
  /** Index of the one with the points. */
  selected?: number;
  /** Of the curves, followed by "-0", "-1". */
  testId: string;
}) {
  const active = envelopes[selected];
  if (active === undefined) return null;
  const settings = settingsOf(active);
  const { attackEnd, decayEnd, holdEnd, releaseEnd } = stageEnds(settings);
  const axis = linearAxis(
    0,
    1,
    [attackEnd, decayEnd, holdEnd, releaseEnd].map((value) => ({ value })),
  );
  const color = selected === 0 ? "var(--color-accent)" : "var(--color-text-strong)";
  const prefix = active.name === "" ? "" : `${active.name} `;
  const sustain: PointParameter = {
    control: active.sustain,
    label: "Sustain",
    scale: parameterScale(levelAxis, active.sustain.parameter, roundPercent),
    step: percentStep,
  };
  const curve = (envelope: EnvelopeControls, index: number) => {
    const shape = settingsOf(envelope);
    return (
      <GraphCurve
        key={index}
        valueAt={(position) => {
          const level = drawnLevel(shape, position);
          return level === null ? null : level * 100;
        }}
        {...(index === selected ? { fillFrom: 0 } : {})}
        second={index > 0}
        perPx={4}
        testId={`${testId}-${String(index)}`}
      />
    );
  };
  const attack = timeParameter(active.attack, "Attack", 0);
  const decay = timeParameter(active.decay, "Decay", attackEnd);
  const release = timeParameter(active.release, "Release", holdEnd);
  return (
    <Graph label={label} x={axis} y={levelAxis}>
      {envelopes.map((envelope, index) => (index === selected ? null : curve(envelope, index)))}
      {curve(active, selected)}
      {/* Another envelope has points of its own: a drag that is under way when it is selected ends there. */}
      <GraphPoint
        key={`${prefix}A`}
        name={`${prefix}attack point`}
        title=""
        mark="A"
        color={color}
        x={attack}
        y={100}
        wheel={attack}
      />
      <GraphPoint
        key={`${prefix}D`}
        name={`${prefix}decay and sustain point`}
        title=""
        mark="D"
        color={color}
        x={decay}
        y={sustain}
        wheel={decay}
      />
      <GraphPoint
        key={`${prefix}S`}
        name={`${prefix}sustain point`}
        title=""
        mark="S"
        color={color}
        x={holdEnd}
        y={sustain}
        wheel={sustain}
      />
      <GraphPoint
        key={`${prefix}R`}
        name={`${prefix}release point`}
        title=""
        mark="R"
        color={color}
        x={release}
        y={0}
        wheel={release}
      />
    </Graph>
  );
}
