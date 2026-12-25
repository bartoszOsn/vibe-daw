// The graph of a device panel (T-163): a plot with grid lines and numbers on both axes that fills the room it gets.
// Its children are layers in the coordinates of the axes, drawn in their order: a live canvas (SpectrumLayer), curves
// (GraphCurve) and points to drag (GraphPoint).
import { createContext, type ReactNode, type RefObject, useContext, useMemo, useRef } from "react";
import { useElementSize } from "../layout/useElementSize";
import { curvePath, type GraphAxis } from "./graphAxis";
import "./graph.css";
import { useOnScreen } from "./useOnScreen";

export interface GraphArea {
  x: GraphAxis;
  y: GraphAxis;
  /** Size of the plot in CSS px, 0 until it is measured. */
  width: number;
  height: number;
  plotRef: RefObject<HTMLDivElement | null>;
  /** False while nobody can see the graph: scrolled away, or the page is hidden. Live data stops then. */
  onScreen: boolean;
}

const GraphContext = createContext<GraphArea | null>(null);

export function useGraph(): GraphArea {
  const graph = useContext(GraphContext);
  if (graph === null) throw new Error("useGraph outside a Graph");
  return graph;
}

const percent = (position: number): string => `${String(position * 100)}%`;

export function Graph({
  label,
  x,
  y,
  children,
}: {
  /** Accessible name, e.g. "EQ curve". */
  label: string;
  x: GraphAxis;
  y: GraphAxis;
  children: ReactNode;
}) {
  const plotRef = useRef<HTMLDivElement>(null);
  const { width, height } = useElementSize(plotRef);
  const onScreen = useOnScreen(plotRef);
  const area = useMemo(
    () => ({ x, y, width, height, plotRef, onScreen }),
    [x, y, width, height, plotRef, onScreen],
  );
  return (
    <div className="graph" role="group" aria-label={label}>
      <div className="graph-plot" ref={plotRef}>
        <div className="graph-grid" aria-hidden="true">
          {x.ticks.map(({ value, label: text }) => (
            <div
              key={value}
              className="graph-line graph-line-x"
              data-labelled={text !== undefined}
              style={{ left: percent(x.toPosition(value)) }}
            >
              {text === undefined ? null : <span>{text}</span>}
            </div>
          ))}
          {y.ticks.map(({ value, label: text }) => (
            <div
              key={value}
              className="graph-line graph-line-y"
              data-labelled={text !== undefined}
              data-zero={value === 0}
              style={{ bottom: percent(y.toPosition(value)) }}
            >
              {text === undefined ? null : <span>{text}</span>}
            </div>
          ))}
        </div>
        {width > 0 && height > 0 ? <GraphContext value={area}>{children}</GraphContext> : null}
      </div>
    </div>
  );
}

/** A curve over the x axis. `valueAt` gives null where there is nothing to draw; `fillFrom` fills to that value. */
export function GraphCurve({
  valueAt,
  fillFrom,
  reference = false,
  second = false,
  perPx,
  testId,
}: {
  valueAt: (x: number) => number | null;
  fillFrom?: number;
  /** A thin dashed line to compare the curve with, e.g. "output = input". */
  reference?: boolean;
  /** The other of two curves in one graph, in white. */
  second?: boolean;
  /** Points per pixel, more than 1 for a curve with steep edges or corners. */
  perPx?: number;
  testId?: string;
}) {
  const { x, y, width, height } = useGraph();
  const path = curvePath(x, y, width, height, valueAt, perPx);
  const base = fillFrom === undefined ? 0 : (1 - y.toPosition(fillFrom)) * height;
  // The fill runs along the curve and back on the base line, from the first to the last drawn pixel.
  const ends = [...path.matchAll(/[ML]([\d.]+) /g)];
  const [first, last] = [ends[0]?.[1], ends[ends.length - 1]?.[1]];
  return (
    <svg
      className="graph-curve"
      data-reference={reference}
      data-second={second}
      width={width}
      height={height}
      aria-hidden="true"
    >
      {fillFrom === undefined || first === undefined || last === undefined ? null : (
        <path className="graph-curve-fill" d={`${path}L${last} ${String(base)}L${first} ${String(base)}Z`} />
      )}
      <path className="graph-curve-line" d={path} data-testid={testId} />
    </svg>
  );
}

export interface GraphStem {
  /** On the x axis. */
  at: number;
  /** The height, on the y axis. */
  value: number;
}

/** As in graph.css. */
const STEM_WIDTH_PX = 3;

/** Upright lines from the bottom of the graph, for single events such as the repeats of a delay (T-165). */
export function GraphStems({
  stems,
  muted = false,
  testId,
}: {
  stems: readonly GraphStem[];
  /** Grey: for comparison, not what the device adds. */
  muted?: boolean;
  testId?: string;
}) {
  const { x, y, width, height } = useGraph();
  const path = stems
    .filter(({ at, value }) => at <= x.max && value > y.min)
    .map(({ at, value }) => {
      const top = (1 - y.toPosition(value)) * height;
      // One at the left end would be cut in half.
      const left = Math.max(STEM_WIDTH_PX / 2, x.toPosition(at) * width);
      return `M${left.toFixed(2)} ${String(height)}V${top.toFixed(2)}`;
    });
  return (
    <svg className="graph-curve" width={width} height={height} aria-hidden="true">
      <path className="graph-stem" data-muted={muted} d={path.join("")} data-testid={testId} />
    </svg>
  );
}

/** A dashed vertical line at a value of the x axis, e.g. a threshold. */
export function GraphMarker({ at }: { at: number }) {
  const { x } = useGraph();
  return <div className="graph-marker" aria-hidden="true" style={{ left: percent(x.toPosition(at)) }} />;
}
