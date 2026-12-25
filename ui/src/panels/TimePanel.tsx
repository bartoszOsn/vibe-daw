// Layout of the panels of delay, reverb and chorus (T-165): a line of text over the graph, the numbers next to it.
import type { ReactNode } from "react";
import "./timePanel.css";

export function TimePanel({
  caption,
  graph,
  numbers,
}: {
  caption: ReactNode;
  graph: ReactNode;
  numbers: ReactNode;
}) {
  return (
    <div className="time-panel">
      <div className="time-panel-drawing">
        <div className="time-panel-caption" data-testid="panel-caption">
          {caption}
        </div>
        {graph}
      </div>
      {numbers}
    </div>
  );
}

/** The name of a curve, with its colour. */
export function CurveKey({ second = false, children }: { second?: boolean; children: ReactNode }) {
  return (
    <span className="curve-key" data-second={second}>
      {children}
    </span>
  );
}
