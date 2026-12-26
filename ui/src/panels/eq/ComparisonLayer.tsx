// The live spectra of the EQ graph (T-163, T-166). Alone: what goes into the EQ as a line, what comes out as an area.
// With another track: both tracks as they sound in the mix, behind their faders, this one as the area and the other as a
// line, because that is what hides or does not hide. Where they hide each other, the graph is hatched, with a bar on top,
// so the marks can be told from the spectra without colour.
import type { LiveDataParams } from "@vibe-daw/schema";
import { useLayoutEffect, useState } from "react";
import { ChoiceControl } from "../../controls/OptionControls";
import type { GraphArea } from "../Graph";
import { LiveCanvas, type LiveDrawing } from "../LiveCanvas";
import { LiveMasking } from "../liveMasking";
import { frequencyAt } from "../masking";
import { SpectrumDrawing } from "../SpectrumLayer";
import { type Compared, comparisonOptions } from "./comparison";
import type { Comparison } from "./comparisonChoice";

const BAR_HEIGHT_PX = 3;
/** Distance of the hatch lines along the x axis. */
const HATCH_PX = 6;

/** Diagonal lines that go on seamlessly over the whole graph. */
function hatchOver(context: CanvasRenderingContext2D, width: number, height: number): void {
  context.beginPath();
  for (let x = -height; x < width; x += HATCH_PX) {
    context.moveTo(x, height);
    context.lineTo(x + height, 0);
  }
  context.stroke();
}

function drawMarks(context: CanvasRenderingContext2D, graph: GraphArea, shown: readonly number[]): void {
  const { width, height, x } = graph;
  const colour = getComputedStyle(context.canvas).getPropertyValue("--spectrum-collision");
  const edge = (bin: number): number =>
    Math.min(width, Math.max(0, Math.round(x.toPosition(frequencyAt(bin)) * width)));
  context.save();
  context.fillStyle = colour;
  context.strokeStyle = colour;
  context.lineWidth = 1;
  // Neighbours that are shown equally are one piece, usually a whole area.
  for (let first = 0; first < shown.length;) {
    const level = shown[first] ?? 0;
    let end = first + 1;
    while (end < shown.length && shown[end] === level) end += 1;
    if (level > 0) {
      const left = edge(first - 0.5);
      const pieceWidth = edge(end - 0.5) - left;
      context.save();
      context.beginPath();
      context.rect(left, 0, pieceWidth, height);
      context.clip();
      context.globalAlpha = 0.16 * level;
      context.fillRect(left, 0, pieceWidth, height);
      context.globalAlpha = 0.6 * level;
      hatchOver(context, width, height);
      context.globalAlpha = level;
      context.fillRect(left, 0, pieceWidth, BAR_HEIGHT_PX);
      context.restore();
    }
    first = end;
  }
  context.restore();
}

class ComparisonDrawing implements LiveDrawing {
  private readonly own = new SpectrumDrawing();
  private readonly other = new SpectrumDrawing(true);
  private readonly masking = new LiveMasking();
  private marked = true;

  mark(marked: boolean): void {
    this.marked = marked;
  }

  receive(data: LiveDataParams | null, frequencies: readonly number[], now: number): void {
    this.own.receive(data, frequencies);
    this.listen(0, data, now);
  }

  receiveOther(data: LiveDataParams | null, frequencies: readonly number[], now: number): void {
    this.other.receive(data, frequencies);
    this.listen(1, data, now);
  }

  draw(context: CanvasRenderingContext2D, graph: GraphArea, now: number): boolean {
    const shown = this.masking.step(now);
    if (shown !== null) drawMarks(context, graph, shown);
    const ownMoves = this.own.draw(context, graph, now);
    const otherMoves = this.other.draw(context, graph, now);
    return ownMoves || otherMoves || shown !== null;
  }

  private listen(side: 0 | 1, data: LiveDataParams | null, now: number): void {
    // The device's own data is not what is compared.
    if (this.marked && data?.trackId !== undefined) this.masking.hear(side, data.output.spectrum, now);
    else if (data === null || !this.marked) this.masking.forget(side);
  }
}

export function ComparisonLayer({
  deviceId,
  trackId,
  compared,
}: {
  deviceId: string;
  trackId: string;
  compared: Compared | null;
}) {
  const [drawing] = useState(() => new ComparisonDrawing());
  const marked = compared?.marked ?? false;
  useLayoutEffect(() => drawing.mark(marked), [drawing, marked]);
  return (
    <>
      <LiveCanvas
        // One watch for each spectrum that is drawn, not a third for the comparison.
        target={compared === null ? { deviceId } : { trackId }}
        otherTarget={compared === null ? undefined : { trackId: compared.otherId }}
        drawing={drawing}
        className="graph-canvas graph-spectrum"
        testId={`spectrum-${deviceId}`}
      />
      {compared === null || compared.note === null ? null : (
        <div className="eq-compare-note" title={compared.note} data-testid={`eq-compare-note-${deviceId}`}>
          {compared.note}
        </div>
      )}
    </>
  );
}

export function ComparisonControl({
  deviceName,
  deviceId,
  trackId,
  tracks,
  otherId,
  choose,
}: Comparison & { deviceName: string; deviceId: string; trackId: string }) {
  const options = comparisonOptions(tracks, trackId);
  return (
    <div className="eq-compare">
      <span className="eq-compare-name" aria-hidden="true">
        Compare
      </span>
      <ChoiceControl
        label={`${deviceName} compare with track`}
        enabled={options.length > 0}
        title={
          options.length === 0
            ? "There is no other track to compare with"
            : "Shows the live spectrum of another track as a line, and hatches the graph where both tracks hide each other. Both are drawn as they sound in the mix, behind their faders"
        }
        testId={`eq-compare-${deviceId}`}
        onReset={() => choose(null)}
        options={["None", ...options.map(({ label }) => label)]}
        selected={options.findIndex(({ id }) => id === otherId) + 1}
        onSelect={(index) => choose(options[index - 1]?.id ?? null)}
      />
    </div>
  );
}
