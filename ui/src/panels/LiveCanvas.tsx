// A canvas layer of a graph that draws live data (T-163). Messages go straight to the canvas: nothing here renders a
// React component while music plays. It draws at most once per frame of the screen, and only while something moves. The
// data stops (live.unwatch) while the graph is off screen and when it unmounts.
import type { LiveDataParams } from "@vibe-daw/schema";
import { useEffect, useLayoutEffect, useRef } from "react";
import { liveDataOf, type LiveTarget } from "../engine/liveData";
import { type GraphArea, useGraph } from "./Graph";
import { usePanel } from "./panelContext";

export interface LiveDrawing {
  /** Takes a message (null: the data has stopped for good) that arrived at `now` (ms). */
  receive(data: LiveDataParams | null, frequencies: readonly number[], now: number): void;
  /** Draws the state at `now` on a cleared canvas, in CSS px; returns true to be called again for the next frame. */
  draw(context: CanvasRenderingContext2D, graph: GraphArea, now: number): boolean;
}

/** `drawing` must stay the same object as long as its state is to be kept (useState). */
export function LiveCanvas({
  target,
  drawing,
  className,
  testId,
}: {
  target: LiveTarget;
  drawing: LiveDrawing;
  className: string;
  testId?: string;
}) {
  const { client } = usePanel();
  const graph = useGraph();
  const { width, height, onScreen } = graph;
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const latest = useRef(graph);
  /** Asks for one more frame while the canvas is live. */
  const redraw = useRef<(() => void) | null>(null);
  useLayoutEffect(() => {
    latest.current = graph;
  });
  const deviceId = "deviceId" in target ? target.deviceId : undefined;
  const trackId = "trackId" in target ? target.trackId : undefined;

  useEffect(() => {
    const canvas = canvasRef.current;
    const context = canvas?.getContext("2d") ?? null;
    if (canvas === null || context === null || !onScreen) return;
    let frame: number | null = null;
    const draw = (now: number): void => {
      const { width, height } = latest.current;
      const scale = window.devicePixelRatio;
      const [pixelWidth, pixelHeight] = [Math.round(width * scale), Math.round(height * scale)];
      // Setting the size clears the canvas and is slow, so only for a real change (also of the screen's scale).
      if (canvas.width !== pixelWidth || canvas.height !== pixelHeight) {
        canvas.width = pixelWidth;
        canvas.height = pixelHeight;
      }
      context.setTransform(scale, 0, 0, scale, 0, 0);
      context.clearRect(0, 0, width, height);
      frame = drawing.draw(context, latest.current, now) ? requestAnimationFrame(draw) : null;
    };
    const schedule = (): void => {
      frame ??= requestAnimationFrame(draw);
    };
    const unsubscribe = liveDataOf(client).subscribe(
      deviceId === undefined ? { trackId: trackId ?? "" } : { deviceId },
      (data, frequencies) => {
        drawing.receive(data, frequencies, performance.now());
        schedule();
      },
    );
    redraw.current = schedule;
    schedule(); // what was drawn before a time off screen is out of date
    return () => {
      redraw.current = null;
      unsubscribe();
      if (frame !== null) cancelAnimationFrame(frame);
      drawing.receive(null, [], performance.now());
    };
  }, [client, deviceId, trackId, drawing, onScreen]);

  // A change of the size only draws again; the subscription goes on.
  useEffect(() => redraw.current?.(), [width, height]);

  return <canvas ref={canvasRef} className={className} aria-hidden="true" data-testid={testId} />;
}
