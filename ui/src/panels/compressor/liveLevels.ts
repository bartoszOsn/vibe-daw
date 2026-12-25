// The two live layers of the compressor panel (T-164): the dot of the input level on the curve, and the scrolling graph
// of the gain reduction. Both only draw on their canvas (LiveCanvas), so nothing here renders React.
import type { LiveDataParams } from "@vibe-daw/schema";
import { decayedLevel } from "../../mixer/meterStore";
import type { GraphArea } from "../Graph";
import type { LiveDrawing } from "../LiveCanvas";
import { type CompressorSettings, compressorOutputDb } from "./compressorCurve";

/** How fast the dot falls when the sound gets quieter. */
const DOT_FALL_DB_PER_S = 40;
const DOT_RADIUS_PX = 4;

const UNCHANGED: CompressorSettings = { threshold: 0, ratio: 1, makeup: 0 };

export class InputDotDrawing implements LiveDrawing {
  private settings = UNCHANGED;
  private target = -Infinity;
  private level = -Infinity;
  private drawnAt: number | null = null;

  /** The curve on which the dot moves; null: the sound passes unchanged (bypass), so output = input. */
  follow(settings: CompressorSettings | null): void {
    this.settings = settings ?? UNCHANGED;
  }

  receive(data: LiveDataParams | null): void {
    this.target = data?.input?.peakDb ?? -Infinity;
  }

  draw(context: CanvasRenderingContext2D, graph: GraphArea, now: number): boolean {
    const floor = graph.x.min;
    const elapsed = this.drawnAt === null ? 0 : now - this.drawnAt;
    this.level = decayedLevel(
      Math.max(floor, this.level),
      Math.max(floor, this.target),
      elapsed,
      DOT_FALL_DB_PER_S,
    );
    const visible = this.level > floor;
    this.drawnAt = visible ? now : null;
    if (!visible) return false;
    const input = Math.min(this.level, graph.x.max);
    const x = graph.x.toPosition(input) * graph.width;
    const y = (1 - graph.y.toPosition(compressorOutputDb(this.settings, input))) * graph.height;
    const style = getComputedStyle(context.canvas);
    context.beginPath();
    context.arc(x, y, DOT_RADIUS_PX, 0, 2 * Math.PI);
    context.fillStyle = style.getPropertyValue("--live-dot");
    context.fill();
    context.strokeStyle = style.getPropertyValue("--live-dot-edge");
    context.lineWidth = 1.5;
    context.stroke();
    return true;
  }
}

/** Length of the scrolling graph. */
export const REDUCTION_SECONDS = 6;
/** Without a message for this long the value has rested: the engine sends nothing while there is silence. */
const PAUSE_MS = 250;
/** Time between two messages of the engine. */
const MESSAGE_MS = 33;
/** The number shows the strongest reduction of each such time, so that it can be read. */
const NUMBER_MS = 250;

interface Reduction {
  at: number;
  /** dB, 0 or more. */
  db: number;
}

export class ReductionDrawing implements LiveDrawing {
  /** Oldest first; the last one holds until the next message. */
  private history: Reduction[] = [];
  private strongest = 0;
  private number = 0;
  private numberAt = -Infinity;

  receive(data: LiveDataParams | null, _frequencies: readonly number[], now: number): void {
    const db = data?.gainReductionDb ?? 0;
    const last = this.history[this.history.length - 1];
    if (now - (last?.at ?? -Infinity) > PAUSE_MS)
      this.history.push({ at: now - MESSAGE_MS, db: last?.db ?? 0 });
    this.history.push({ at: now, db });
    // After the end of the data (off screen, connection lost) an old value must not come back as the number.
    this.strongest = data === null ? 0 : Math.max(this.strongest, db);
    // Also bounded while nobody draws.
    this.forget(now);
  }

  draw(context: CanvasRenderingContext2D, graph: GraphArea, now: number): boolean {
    this.forget(now);
    const last = this.history[this.history.length - 1]?.db ?? 0;
    const moving = this.history.some(({ db }) => db > 0);
    if (!moving || now - this.numberAt >= NUMBER_MS) {
      this.number = Math.max(last, this.strongest);
      this.strongest = 0;
      this.numberAt = moving ? now : -Infinity;
    }

    const style = getComputedStyle(context.canvas);
    const xOf = (at: number): number => graph.x.toPosition(Math.min(0, (at - now) / 1000)) * graph.width;
    const yOf = (db: number): number => (1 - graph.y.toPosition(Math.max(graph.y.min, -db))) * graph.height;
    const top = yOf(0);
    const trace = (): void => {
      context.beginPath();
      context.moveTo(0, yOf(this.history[0]?.db ?? 0));
      for (const { at, db } of this.history) context.lineTo(xOf(at), yOf(db));
      context.lineTo(graph.width, yOf(last));
    };
    if (moving) {
      trace();
      context.lineTo(graph.width, top);
      context.lineTo(0, top);
      context.fillStyle = style.getPropertyValue("--reduction-area");
      context.fill();
      trace();
      context.strokeStyle = style.getPropertyValue("--reduction-line");
      context.lineWidth = 1.5;
      context.stroke();
    }
    context.fillStyle = style.getPropertyValue("--reduction-number");
    context.font = `${style.fontSize} ${style.fontFamily}`;
    context.textBaseline = "bottom";
    context.fillText(
      `GR  ${this.number > 0 ? "\u2212" : ""}${this.number.toFixed(1)} dB`,
      4,
      graph.height - 3,
    );
    return moving;
  }

  /** Drops what has left the graph, except the newest of it: the line starts there. */
  private forget(now: number): void {
    const start = now - REDUCTION_SECONDS * 1000;
    const firstInside = this.history.findIndex(({ at }) => at > start);
    const kept = firstInside === -1 ? this.history.length - 1 : firstInside - 1;
    if (kept > 0) this.history.splice(0, kept);
  }
}
