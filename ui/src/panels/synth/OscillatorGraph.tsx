// The waves of the synth's oscillators at their levels, and behind them what they send into the filter together: the sum
// as an area, with a band around it as wide as the noise (T-167). The time axis counts waves of the played note.
import { curvePath, linearAxis } from "../graphAxis";
import { Graph, GraphCurve, useGraph } from "../Graph";
import { usePanel } from "../panelContext";
import { mixValue, type OscillatorSettings, oscillatorValue, shownWaves } from "./synthSound";

/** Enough for the steep edges, and for up to eight waves per pixel row of the highest octaves. */
const PER_PX = 4;

export function OscillatorGraph({
  oscillators,
  noise,
}: {
  oscillators: readonly OscillatorSettings[];
  /** 0..1. */
  noise: number;
}) {
  const { device } = usePanel();
  const waves = shownWaves(oscillators);
  // The scale follows the levels, not the wave, so it is steady while pitch and waveform change.
  const loudest = oscillators.reduce((sum, { level }) => sum + level, noise);
  const top = [1, 2].find((limit) => loudest <= limit + 1e-6) ?? 3;
  const x = linearAxis(
    0,
    waves,
    Array.from({ length: waves + 1 }, (_, wave) =>
      wave === 0 || wave === waves ? { value: wave, label: String(wave) } : { value: wave },
    ),
  );
  const y = linearAxis(
    -top * 1.05,
    top * 1.05,
    [-top, 0, top].map((value) => ({ value, label: String(value).replace("-", "\u2212") })),
  );
  return (
    <Graph label={`${device.name} oscillators`} x={x} y={y}>
      <Mix oscillators={oscillators} noise={noise} />
      {oscillators.map((oscillator, index) => (
        <GraphCurve
          key={index}
          // An oscillator that is off has no line.
          valueAt={(at) => (oscillator.level > 0 ? oscillatorValue(oscillator, at) : null)}
          second={index > 0}
          perPx={PER_PX}
          testId={`synth-osc${String(index + 1)}-${device.id}`}
        />
      ))}
    </Graph>
  );
}

function Mix({ oscillators, noise }: { oscillators: readonly OscillatorSettings[]; noise: number }) {
  const { device } = usePanel();
  const { x, y, width, height } = useGraph();
  const path = (shift: number): string =>
    curvePath(x, y, width, height, (at) => mixValue(oscillators, at) + shift, PER_PX);
  const middle = path(0);
  const zero = String((1 - y.toPosition(0)) * height);
  // Along the upper edge, and back along the lower one.
  const back = path(-noise)
    .split(/[ML]/)
    .filter((point) => point !== "")
    .reverse()
    .join("L");
  return (
    <svg className="graph-curve synth-mix" width={width} height={height} aria-hidden="true">
      {noise > 0 ? (
        <path
          className="synth-mix-noise"
          d={`${path(noise)}L${back}Z`}
          data-testid={`synth-noise-${device.id}`}
        />
      ) : null}
      <path className="synth-mix-area" d={`${middle}L${String(width)} ${zero}L0 ${zero}Z`} />
      <path className="synth-mix-line" d={middle} data-testid={`synth-mix-${device.id}`} />
    </svg>
  );
}
