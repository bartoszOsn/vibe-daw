// Panel of the built-in drum synth (T-169, PRD 9.10, 9.11): eight pads, the waveform of the selected drum as the engine
// renders it, and its parameters. The point on the waveform stands where the drum has faded away and moves its decay.
import type { DrumSynthDrum } from "@vibe-daw/schema";
import { useState } from "react";
import { NamedParameter } from "../../devices/ParameterInput";
import type { ParameterControl } from "../../devices/useParameterControl";
import { Graph, useGraph } from "../Graph";
import { factorStep, type GraphAxis, linearAxis, parameterScale, roundToStep } from "../graphAxis";
import { GraphPoint } from "../GraphPoint";
import { usePanel, usePanelParameter } from "../panelContext";
import type { PanelDefinition } from "../panelRegistry";
import { timeAxis, useAxisLength } from "../timeAxis";
import { DrumPads } from "./DrumPads";
import {
  decayStart,
  type DrumDefinition,
  DRUMS,
  hitLength,
  parameterIdsOf,
  waveformPath,
  waveformTop,
} from "./drums";
import { useDrumWaveform } from "./useDrumWaveform";
import "./drumSynthPanel.css";

/** Time axes in ms, up to the longest cymbal. */
const LENGTHS = [20, 50, 100, 200, 400, 800, 1500, 3000, 6000];
const decayStep = factorStep(0.1);

function DrumSynthPanel() {
  // Which drum is shown: a matter of the view, not of the project.
  const [selected, setSelected] = useState<DrumSynthDrum>("kick");
  const drum = DRUMS.find(({ id }) => id === selected);
  return (
    <div className="drum-panel">
      <DrumPads selected={selected} onSelect={setSelected} />
      {drum === undefined ? null : <SelectedDrum key={selected} drum={drum} />}
    </div>
  );
}

function SelectedDrum({ drum }: { drum: DrumDefinition }) {
  const { device } = usePanel();
  const decay = usePanelParameter(`${drum.id}Decay`);
  return (
    <>
      <DrumGraph drum={drum} decay={decay} />
      <div className="drum-numbers" role="group" aria-label={`${device.name} ${drum.name}`}>
        <div className="drum-own-numbers">
          {drum.before.map((name) => (
            <DrumNumber key={name} drum={drum} name={name} />
          ))}
          <NamedParameter control={decay} name="Decay" />
          {drum.after.map((name) => (
            <DrumNumber key={name} drum={drum} name={name} />
          ))}
        </div>
        <div className="drum-mix-numbers">
          <DrumNumber drum={drum} name="Volume" />
          <DrumNumber drum={drum} name="Pan" />
        </div>
      </div>
    </>
  );
}

function DrumNumber({ drum, name }: { drum: DrumDefinition; name: string }) {
  const control = usePanelParameter(drum.id + name);
  // "Kick Pitch Decay" without the drum, whose pad is lit next to it.
  return <NamedParameter control={control} name={control.parameter.name.slice(drum.name.length + 1)} />;
}

/** Lines at the top of the scale and at half of it (6 dB less), on both sides of the middle. */
function amplitudeAxis(top: number): GraphAxis {
  const decibels = (sample: number): string => {
    const db = Math.round(20 * Math.log10(sample));
    return db < 0 ? `\u2212${String(-db)}` : db > 0 ? `+${String(db)}` : "0";
  };
  const lines = [top, top / 2].flatMap((sample) => [
    { value: sample, label: decibels(sample) },
    { value: -sample, label: decibels(sample) },
  ]);
  return linearAxis(-top, top, [...lines, { value: 0 }]);
}

function DrumGraph({ drum, decay }: { drum: DrumDefinition; decay: ParameterControl }) {
  const { device, parameters } = usePanel();
  const waveform = useDrumWaveform(
    drum.id,
    parameterIdsOf(drum).filter((id) => id !== `${drum.id}Pan`),
  );
  const valueOf = (id: string): number => parameters.get(id)?.value ?? 0;
  const start = decayStart(drum.id, valueOf);
  const { length, onDrag } = useAxisLength(hitLength(drum.id, decay.shown.value ?? 0, valueOf), LENGTHS);
  // Rests during a drag, as the axis does: another Spread from an agent must not move the decay.
  const [heldStart, setHeldStart] = useState<number | null>(null);
  const from = heldStart ?? start;
  const longest = decay.parameter.maxValue ?? 6000;
  const point = {
    control: decay,
    label: "Decay",
    // The whole way is that of the longest decay; the graph shows the first part of it.
    scale: parameterScale(linearAxis(-from, longest), decay.parameter, (ms) => roundToStep(ms, 0.1)),
    reach: (longest + from) / length,
    step: decayStep,
  };
  const peak = waveform === null ? 0 : Math.max(...waveform.max, ...waveform.min.map((sample) => -sample));
  return (
    <Graph
      label={`${device.name} ${drum.name} waveform`}
      x={timeAxis(length)}
      y={amplitudeAxis(waveformTop(drum.id, peak))}
    >
      {waveform === null ? null : <Waveform waveform={waveform} testId={`drum-waveform-${device.id}`} />}
      <GraphPoint
        name={`${drum.name} decay point`}
        mark="D"
        color="var(--color-accent)"
        x={point}
        y={0}
        wheel={point}
        showNumbers={false}
        onDrag={(dragging) => {
          onDrag(dragging);
          setHeldStart(dragging ? from : null);
        }}
      />
    </Graph>
  );
}

function Waveform({ waveform, testId }: { waveform: Parameters<typeof waveformPath>[0]; testId: string }) {
  const { x, y, width, height } = useGraph();
  const path = waveformPath(
    waveform,
    (ms) => x.toPosition(ms) * width,
    (sample) => (1 - y.toPosition(sample)) * height,
  );
  return (
    <svg className="graph-curve" width={width} height={height} aria-hidden="true">
      <path className="drum-waveform" d={path} data-testid={testId} />
    </svg>
  );
}

export const drumSynthPanel: PanelDefinition = {
  pluginId: "drumSynth",
  parameterIds: DRUMS.flatMap(parameterIdsOf),
  width: 880,
  // ADR T-145-1: -25.7 to -26.2 LUFS against -23.4.
  presets: { prompt: "Load kit\u2026", others: "Kits, about 2.5 dB quieter than Init" },
  Panel: DrumSynthPanel,
};
