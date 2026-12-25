// Panel of the built-in synth (T-167, PRD 9.10), grouped as in Ableton's devices: oscillators, filter, envelopes, output.
// Every parameter has its number, and the drawings show what the engine makes of them (synthSound, envelopeShape).
import { type ReactNode, useState } from "react";
import { ParameterInput } from "../../devices/ParameterInput";
import type { ParameterControl } from "../../devices/useParameterControl";
import { type EnvelopeControls, EnvelopeGraph } from "../EnvelopeGraph";
import { filterGainAxis, resonanceScale, resonanceStep, roundResonance } from "../filter/filterAxes";
import { Graph, GraphCurve } from "../Graph";
import {
  frequencyAxis,
  narrowFrequencyAxis,
  parameterScale,
  roundFrequency,
  roundToStep,
  semitoneStep,
} from "../graphAxis";
import { GraphPoint } from "../GraphPoint";
import { usePanel, usePanelParameter, useSampleRate } from "../panelContext";
import type { PanelDefinition } from "../panelRegistry";
import { SpectrumLayer } from "../SpectrumLayer";
import { CurveKey } from "../TimePanel";
import { OscillatorGraph } from "./OscillatorGraph";
import {
  envelopeCutoff,
  FILTER_KINDS,
  type OscillatorSettings,
  synthFilterDb,
  type SynthFilterSettings,
} from "./synthSound";
import "./synthPanel.css";

/** Where the point of the envelope amount stands: below the slope of any filter near its cutoff. */
const AMOUNT_DB = -26;
const amountStep = (from: number, steps: number, fine: boolean): number =>
  roundToStep(from + steps * (fine ? 0.01 : 0.25), 0.01);

/** Of a choice: at once, while the engine has not answered yet, only the position is new. */
const choiceIndex = ({ parameter, shown }: ParameterControl): number =>
  Math.round(shown.normalized * Math.max(0, (parameter.choices?.length ?? 1) - 1));

function SynthPanel() {
  return (
    <div className="synth-panel">
      <Oscillators />
      <Filter />
      <Envelopes />
      <Output />
    </div>
  );
}

function Group({ name, title, children }: { name: string; title?: ReactNode; children: ReactNode }) {
  const { device } = usePanel();
  return (
    <section className={`synth-group synth-${name.toLowerCase()}`} aria-label={`${device.name} ${name}`}>
      <div className="synth-group-title">{title ?? name}</div>
      {children}
    </section>
  );
}

interface OscillatorControls {
  waveform: ParameterControl;
  octave: ParameterControl;
  detune: ParameterControl;
  level: ParameterControl;
}

function useOscillator(number: 1 | 2): OscillatorControls {
  const id = `osc${String(number)}`;
  return {
    waveform: usePanelParameter(`${id}Waveform`),
    octave: usePanelParameter(`${id}Octave`),
    detune: usePanelParameter(`${id}Detune`),
    level: usePanelParameter(`${id}Level`),
  };
}

const oscillatorSettings = ({ waveform, octave, detune, level }: OscillatorControls): OscillatorSettings => ({
  waveform: choiceIndex(waveform),
  octave: Math.round(octave.shown.value ?? 0),
  detune: detune.shown.value ?? 0,
  level: (level.shown.value ?? 0) / 100,
});

function Oscillators() {
  const oscillators = [useOscillator(1), useOscillator(2)];
  const noise = usePanelParameter("noiseLevel");
  return (
    <Group
      name="Oscillators"
      title={
        <>
          Oscillators <span className="synth-mix-key">mix</span>
        </>
      }
    >
      <OscillatorGraph
        oscillators={oscillators.map(oscillatorSettings)}
        noise={(noise.shown.value ?? 0) / 100}
      />
      <div className="synth-numbers">
        <span />
        <Head>Wave</Head>
        <Head>Oct</Head>
        <Head>Cents</Head>
        <Head>Level</Head>
        {oscillators.map(({ waveform, octave, detune, level }, index) => (
          <div key={index} className="synth-row">
            <CurveKey second={index > 0}>{index + 1}</CurveKey>
            <ParameterInput control={waveform} />
            <ParameterInput control={octave} hideUnit />
            <ParameterInput control={detune} hideUnit />
            <ParameterInput control={level} hideUnit />
          </div>
        ))}
        <span className="synth-noise-name">Noise</span>
        <ParameterInput control={noise} hideUnit />
      </div>
    </Group>
  );
}

const Head = ({ children }: { children: ReactNode }) => <span className="synth-head">{children}</span>;

function Filter() {
  const { device } = usePanel();
  const sampleRate = useSampleRate();
  const type = usePanelParameter("filterType");
  const cutoff = usePanelParameter("filterCutoff");
  const resonance = usePanelParameter("filterResonance");
  const amount = usePanelParameter("filterEnvAmount");
  const settings: SynthFilterSettings = {
    kind: FILTER_KINDS[choiceIndex(type)] ?? "lowPass",
    cutoff: cutoff.shown.value ?? 1000,
    resonance: resonance.shown.value ?? 1,
  };
  const octaves = amount.shown.value ?? 0;
  const atPeak = { ...settings, cutoff: envelopeCutoff(settings.cutoff, octaves) };
  const resonanceParameter = {
    control: resonance,
    label: "Q",
    scale: parameterScale(resonanceScale, resonance.parameter, roundResonance),
    step: resonanceStep,
    // The peak of the band-pass is always 0 dB.
    ...(settings.kind === "bandPass" ? { at: 0 } : {}),
  };
  const amountParameter = {
    control: amount,
    label: "Env",
    scale: parameterScale(
      {
        toPosition: (value: number) => frequencyAxis.toPosition(envelopeCutoff(settings.cutoff, value)),
        toValue: (position: number) => Math.log2(frequencyAxis.toValue(position) / settings.cutoff),
      },
      amount.parameter,
      (value) => roundToStep(value, 0.01),
    ),
    step: amountStep,
  };
  return (
    <Group name="Filter">
      <Graph label={`${device.name} filter curve`} x={narrowFrequencyAxis} y={filterGainAxis}>
        <SpectrumLayer target={{ deviceId: device.id }} testId={`spectrum-${device.id}`} />
        {octaves === 0 ? null : (
          <GraphCurve
            valueAt={(frequency) => synthFilterDb(atPeak, sampleRate, frequency)}
            reference
            testId={`synth-filter-peak-${device.id}`}
          />
        )}
        <GraphCurve
          valueAt={(frequency) => synthFilterDb(settings, sampleRate, frequency)}
          fillFrom={filterGainAxis.min}
          testId={`synth-filter-${device.id}`}
        />
        <GraphPoint
          name="Filter envelope amount point"
          title=""
          mark="E"
          color="var(--color-text-strong)"
          x={amountParameter}
          y={AMOUNT_DB}
          wheel={amountParameter}
        />
        <GraphPoint
          name="Filter point"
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
      <div className="synth-numbers">
        {(
          [
            ["Type", type],
            ["Freq", cutoff],
            ["Q", resonance],
            ["Env", amount],
          ] as const
        ).map(([name, control]) => (
          <div key={name} className="synth-row">
            <span title={control.parameter.name}>{name}</span>
            <ParameterInput control={control} />
          </div>
        ))}
      </div>
    </Group>
  );
}

function useEnvelope(name: string, id: string): EnvelopeControls {
  return {
    name,
    attack: usePanelParameter(`${id}Attack`),
    decay: usePanelParameter(`${id}Decay`),
    sustain: usePanelParameter(`${id}Sustain`),
    release: usePanelParameter(`${id}Release`),
  };
}

const STAGES = [
  ["A", "attack", "ms"],
  ["D", "decay", "ms"],
  ["S", "sustain", "%"],
  ["R", "release", "ms"],
] as const;

function Envelopes() {
  const { device } = usePanel();
  const envelopes = [useEnvelope("Amp envelope", "ampEnv"), useEnvelope("Filter envelope", "filterEnv")];
  // Which one has the points: a matter of the view, not of the project.
  const [selected, setSelected] = useState(0);
  return (
    <Group name="Envelopes">
      <EnvelopeGraph
        label={`${device.name} envelopes`}
        envelopes={envelopes}
        selected={selected}
        testId={`synth-envelope-${device.id}`}
      />
      <div className="synth-numbers">
        <span />
        {["Amp", "Filter"].map((name, index) => (
          <button
            key={name}
            type="button"
            className="synth-envelope-name"
            aria-label={`${device.name} ${name} envelope points`}
            aria-pressed={index === selected}
            title={`Show the points of the ${name.toLowerCase()} envelope`}
            onClick={() => setSelected(index)}
          >
            <CurveKey second={index > 0}>{name}</CurveKey>
          </button>
        ))}
        {STAGES.map(([mark, stage, unit]) => (
          <div key={mark} className="synth-row">
            <span title={stage}>
              {mark} <small>{unit}</small>
            </span>
            {envelopes.map((envelope, index) => (
              // Whoever works on a number sees its points.
              <div key={index} onFocus={() => setSelected(index)}>
                <ParameterInput control={envelope[stage]} hideUnit />
              </div>
            ))}
          </div>
        ))}
      </div>
    </Group>
  );
}

function Output() {
  const level = usePanelParameter("level");
  return (
    <Group name="Output">
      <div className="synth-numbers">
        <Head>Level dB</Head>
        <ParameterInput control={level} hideUnit />
      </div>
    </Group>
  );
}

const oscillatorIds = (number: 1 | 2): string[] =>
  ["Waveform", "Octave", "Detune", "Level"].map((name) => `osc${String(number)}${name}`);
const envelopeIds = (id: string): string[] =>
  ["Attack", "Decay", "Sustain", "Release"].map((name) => `${id}${name}`);

export const synthPanel: PanelDefinition = {
  pluginId: "synth",
  parameterIds: [
    ...oscillatorIds(1),
    ...oscillatorIds(2),
    "noiseLevel",
    "filterType",
    "filterCutoff",
    "filterResonance",
    "filterEnvAmount",
    ...envelopeIds("ampEnv"),
    ...envelopeIds("filterEnv"),
    "level",
  ],
  // With its border it fits the device list of a window 1280 px wide, browser and all.
  width: 1026,
  Panel: SynthPanel,
};
