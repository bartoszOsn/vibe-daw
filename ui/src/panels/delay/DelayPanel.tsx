// Panel of the built-in delay (T-165, PRD 9.10): the sound that comes in (grey) and its repeats on a time axis, with a
// grid of note values while the delay follows the tempo. The point on the first repeat moves the time (T) or the note
// value (N); F on the second repeat is dragged up for more feedback. The line above says which of the two times counts.
import { formatTempo } from "../../transport/transportFormat";
import { useTransportValue } from "../../transport/transportStore";
import { Graph, GraphStems } from "../Graph";
import {
  decibelAxis,
  factorStep,
  type GraphAxis,
  type GraphTick,
  linearAxis,
  parameterScale,
  percentStep,
  roundToStep,
} from "../graphAxis";
import { GraphPoint, type PointParameter } from "../GraphPoint";
import { usePanel, usePanelParameter } from "../panelContext";
import { PanelNumbers } from "../PanelNumbers";
import type { PanelDefinition } from "../panelRegistry";
import { formatTime, timeAxis, useAxisLength } from "../timeAxis";
import { TimePanel } from "../TimePanel";
import {
  delayMs,
  type DelaySettings,
  nearestNote,
  noteMs,
  notesByLength,
  noteStep,
  repeatDb,
} from "./delayRepeats";

const DEFAULT_TEMPO = 120;
const levelAxis = decibelAxis(-60, 0, 12);

/** Room for at least four repeats, the last of them not at the very edge. */
const SHOWN_REPEATS = 4.2;
const LENGTHS = [1, 2, 3, 4, 5]
  .flatMap((decade) => [1, 2, 5].map((factor) => factor * 10 ** decade))
  .slice(1);

const timeStep = factorStep(0.1);
/** The height of the graph is the whole range, whatever the mix does to the height of the repeat. */
const feedbackScale = linearAxis(0, 95);

/** A length in quarter notes as a note value: "1/8", "3/4", "2/1". */
function noteLength(beats: number): string {
  let [count, unit] = [beats / 4, 1];
  while (count % 1 !== 0 && unit < 1024) [count, unit] = [count * 2, unit * 2];
  return `${String(count)}/${String(unit)}`;
}

/** Labelled lines every power-of-two note value, at most four, with their times, and a line between them. */
export function rhythmTicks(length: number, bpm: number): GraphTick[] {
  const beatMs = 60000 / bpm;
  const step = 2 ** Math.ceil(Math.log2(length / beatMs / 4.5));
  const ticks: GraphTick[] = [];
  for (let index = 0; (index * step * beatMs) / 2 <= length; index += 1) {
    const beats = (index * step) / 2;
    const value = beats * beatMs;
    if (index % 2 === 1) ticks.push({ value });
    else if (index === 0) ticks.push({ value, label: "0" });
    // A label at the edge would not fit.
    else if (value > length * 0.92) ticks.push({ value });
    else ticks.push({ value, label: `${noteLength(beats)} \u00b7 ${formatTime(value)}` });
  }
  return ticks;
}

/** The point stands where the first repeat of its note value lies. */
const noteScale = (axis: GraphAxis, bpm: number) => ({
  toPosition: (note: number): number => axis.toPosition(noteMs(note, bpm)),
  toValue: (position: number): number => nearestNote(axis.toValue(position), bpm),
});

interface TimePoint {
  name: string;
  title: string;
  parameter: PointParameter;
}

function DelayPanel() {
  const { transport } = usePanel();
  const bpm = useTransportValue(transport, (state) => state?.tempoBpm ?? DEFAULT_TEMPO);
  const time = usePanelParameter("time");
  const sync = usePanelParameter("sync");
  const noteValue = usePanelParameter("noteValue");
  const feedback = usePanelParameter("feedback");
  const mix = usePanelParameter("mix");
  const settings: DelaySettings = {
    time: time.shown.value ?? 250,
    synced: sync.shown.normalized >= 0.5,
    noteValue: Math.round(noteValue.shown.value ?? 0),
    feedback: feedback.shown.value ?? 0,
    mix: mix.shown.value ?? 0,
  };
  const { synced } = settings;
  const note = noteValue.parameter.choices?.[settings.noteValue] ?? "";
  const every = formatTime(delayMs(settings, bpm));
  // "120.00" is right for the transport's field, not for a sentence.
  const tempo = String(Number(formatTempo(bpm)));

  const longestMs = synced
    ? noteMs(notesByLength[notesByLength.length - 1] ?? 0, bpm)
    : (time.parameter.maxValue ?? 2000);
  const pointScale = linearAxis(0, longestMs);
  const timePoint: TimePoint = synced
    ? {
        name: "Note value point",
        title: "Note value",
        parameter: {
          control: noteValue,
          scale: noteScale(pointScale, bpm),
          step: noteStep,
          ends: [notesByLength[0] ?? 0, notesByLength[notesByLength.length - 1] ?? 0],
        },
      }
    : {
        name: "Time point",
        title: "Time",
        parameter: {
          control: time,
          scale: parameterScale(pointScale, time.parameter, (ms) => roundToStep(ms, 0.1)),
          step: timeStep,
        },
      };
  return (
    <TimePanel
      caption={
        <span>
          Repeats every{" "}
          {synced ? (
            <>
              <strong>{note}</strong> = <strong>{every}</strong> at {tempo} BPM
            </>
          ) : (
            <strong>{every}</strong>
          )}
        </span>
      }
      // Another point for the other parameter: a drag that is under way when sync is switched ends there.
      graph={
        <RepeatsGraph
          key={String(synced)}
          settings={settings}
          bpm={bpm}
          longestMs={longestMs}
          timePoint={timePoint}
          feedback={{
            control: feedback,
            scale: parameterScale(feedbackScale, feedback.parameter, (value) => roundToStep(value, 1)),
            at: repeatDb(settings, 2),
            step: percentStep,
          }}
        />
      }
      numbers={
        <PanelNumbers
          controls={[time, sync, noteValue, feedback, mix]}
          unused={
            synced
              ? { control: time, reason: "Not used while Sync is on: the note value counts" }
              : { control: noteValue, reason: "Not used while Sync is off: the time counts" }
          }
        />
      }
    />
  );
}

function RepeatsGraph({
  settings,
  bpm,
  longestMs,
  timePoint,
  feedback,
}: {
  settings: DelaySettings;
  bpm: number;
  longestMs: number;
  timePoint: TimePoint;
  feedback: PointParameter;
}) {
  const { device } = usePanel();
  const every = delayMs(settings, bpm);
  const { length, onDrag } = useAxisLength(every * SHOWN_REPEATS, LENGTHS);
  const axis = timeAxis(length, settings.synced ? rhythmTicks(length, bpm) : undefined);
  const repeats: { at: number; value: number }[] = [];
  for (let repeat = 1; repeat * every <= length; repeat += 1) {
    const value = repeatDb(settings, repeat);
    if (value <= levelAxis.min) break;
    repeats.push({ at: repeat * every, value });
  }
  const parameter = { ...timePoint.parameter, reach: longestMs / length };
  return (
    <Graph label={`${device.name} repeats`} x={axis} y={levelAxis}>
      <GraphStems stems={[{ at: 0, value: repeatDb(settings, 0) }]} muted />
      <GraphStems stems={repeats} testId={`delay-repeats-${device.id}`} />
      <GraphPoint
        name={timePoint.name}
        title={timePoint.title}
        mark={settings.synced ? "N" : "T"}
        color="var(--color-accent)"
        x={parameter}
        y={repeatDb(settings, 1)}
        wheel={parameter}
        onDrag={onDrag}
      />
      <GraphPoint
        name="Feedback point"
        title="Feedback"
        mark="F"
        color="var(--color-accent)"
        x={2 * every}
        y={feedback}
        wheel={feedback}
      />
    </Graph>
  );
}

export const delayPanel: PanelDefinition = {
  pluginId: "delay",
  parameterIds: ["time", "sync", "noteValue", "feedback", "mix"],
  width: 540,
  Panel: DelayPanel,
};
