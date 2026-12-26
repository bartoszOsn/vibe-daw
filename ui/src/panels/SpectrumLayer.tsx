// Live spectrum behind a graph (T-163): what comes out of the device (or of a track) as an area, and what goes into the
// device as a line. Levels rise at once and fall smoothly. They have their own scale: the top of the graph is 0 dBFS.
import type { LiveDataParams } from "@vibe-daw/schema";
import { useState } from "react";
import type { LiveTarget } from "../engine/liveData";
import { decayedLevel } from "../mixer/meterStore";
import type { GraphArea } from "./Graph";
import { LiveCanvas, type LiveDrawing } from "./LiveCanvas";

/** Level at the bottom of the graph. */
export const SPECTRUM_FLOOR_DB = -90;
/** How fast a level falls when the sound gets quieter or stops. */
const FALL_DB_PER_S = 60;

/** The levels one spectrum shows. */
class ShownLevels {
  private shown: number[] = [];
  private target: readonly number[] = [];

  aim(levels: readonly number[]): void {
    this.target = levels;
  }

  /** Moves on by `elapsedMs`; true while a level is above the floor. */
  step(count: number, elapsedMs: number): boolean {
    let visible = false;
    this.shown = Array.from({ length: count }, (_, index) => {
      const target = Math.max(SPECTRUM_FLOOR_DB, this.target[index] ?? SPECTRUM_FLOOR_DB);
      const level = decayedLevel(this.shown[index] ?? SPECTRUM_FLOOR_DB, target, elapsedMs, FALL_DB_PER_S);
      if (level > SPECTRUM_FLOOR_DB) visible = true;
      return level;
    });
    return visible;
  }

  get levels(): readonly number[] {
    return this.shown;
  }
}

export class SpectrumDrawing implements LiveDrawing {
  private frequencies: readonly number[] = [];
  private readonly input = new ShownLevels();
  private readonly output = new ShownLevels();
  private drawnAt: number | null = null;

  /** `other`: the sound of another track to compare with (T-166), a line instead of an area. */
  constructor(private readonly other = false) {}

  receive(data: LiveDataParams | null, frequencies: readonly number[]): void {
    if (frequencies.length > 0) this.frequencies = frequencies;
    this.input.aim(data?.input?.spectrum ?? []);
    this.output.aim(data?.output.spectrum ?? []);
  }

  draw(context: CanvasRenderingContext2D, graph: GraphArea, now: number): boolean {
    const elapsed = this.drawnAt === null ? 0 : now - this.drawnAt;
    const count = this.frequencies.length;
    const outputVisible = this.output.step(count, elapsed);
    const inputVisible = this.input.step(count, elapsed);
    const moving = outputVisible || inputVisible;
    this.drawnAt = moving ? now : null; // the pause until the next sound is no time to fall
    if (!moving) return false;

    const style = getComputedStyle(context.canvas);
    if (outputVisible) {
      this.trace(context, graph, this.output.levels);
      if (this.other) {
        context.strokeStyle = style.getPropertyValue("--spectrum-other");
        context.lineWidth = 1.5;
        context.stroke();
      } else {
        context.lineTo(graph.width, graph.height);
        context.lineTo(0, graph.height);
        context.fillStyle = style.getPropertyValue("--spectrum-output");
        context.fill();
      }
    }
    if (inputVisible) {
      this.trace(context, graph, this.input.levels);
      context.strokeStyle = style.getPropertyValue("--spectrum-input");
      context.lineWidth = 1;
      context.stroke();
    }
    return true;
  }

  private trace(context: CanvasRenderingContext2D, graph: GraphArea, levels: readonly number[]): void {
    context.beginPath();
    levels.forEach((level, index) => {
      const x = graph.x.toPosition(this.frequencies[index] ?? graph.x.min) * graph.width;
      // The other track's line leaves the graph where it is silent, so it does not run along the lower edge.
      const below = this.other && level <= SPECTRUM_FLOOR_DB ? 2 : 0;
      context.lineTo(x, (level / SPECTRUM_FLOOR_DB) * graph.height + below);
    });
  }
}

export function SpectrumLayer({ target, testId }: { target: LiveTarget; testId?: string }) {
  const [drawing] = useState(() => new SpectrumDrawing());
  return (
    <LiveCanvas
      target={target}
      drawing={drawing}
      className="graph-canvas graph-spectrum"
      {...(testId === undefined ? {} : { testId })}
    />
  );
}
