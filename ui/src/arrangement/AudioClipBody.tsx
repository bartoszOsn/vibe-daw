// Body of an audio clip in the arrangement (T-033): the waveform from clip.getPeaks, the fade curves, the
// gain line, and (when editing is available) the fade-in, fade-out and gain handles.
//
// Rendering: SVG, like the MIDI note preview. The waveform is one filled envelope path per channel in a
// bucket x band coordinate system stretched over the clip (preserveAspectRatio="none"), so zooming scales it
// without rebuilding the path until a new resolution arrives. A canvas would need redrawing on every zoom
// step and is harder to inspect in tests; at most 65536 points per clip keeps the paths small enough.
//
// Gestures: each handle drag shows a local preview and sends its value live while it moves (T-101:
// clip.setFades / clip.setGain calls with `gesture`, rate-limited, so the change is audible at once); the
// release ends the gesture, and the engine records the whole drag as one undo step. After the release the
// final value stays shown until a snapshot newer than the engine's answer arrives (or the command fails;
// usePendingValue with the mixer's SnapshotClock), so the handle does not jump back in between. The project
// itself only changes through project.changed.
import type { Clip, ClipLoop, Gesture } from "@vibe-daw/schema";
import {
  type PointerEvent as ReactPointerEvent,
  useContext,
  useEffect,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
} from "react";
import { LiveGesture } from "../engine/liveGesture";
import { useMixerContext, usePendingValue } from "../mixer/useMixer";
import { LoopRepeats } from "./LoopRepeats";
import type { ClipPeaks } from "./useClipPeaks";
import { ClipEditingContext } from "./useClipEditing";
import {
  clampFade,
  draggedGain,
  firstPoints,
  formatGain,
  gainLineFraction,
  levelOnly,
  peakAmplitude,
  waveformPath,
} from "./waveform";

/** Gain change per pixel of vertical drag, and with Shift (fine). */
const DB_PER_PIXEL = 0.5;
const FINE_DB_PER_PIXEL = 0.1;
/** Keeps fadeIn + fadeOut strictly within the clip length despite floating-point rounding. */
const FADE_EPSILON = 1e-9;
/**
 * Narrowest clip (px) that shows the handles: two edge resize zones, two fade handles and room left to grab
 * the clip itself. Narrower clips are edited by zooming in.
 */
const MIN_HANDLES_WIDTH_PX = 48;
/** Fade handles stay clear of the clip's edge resize zones (T-028), which span the full clip height. */
const HANDLE_INSET = "var(--size-clip-resize-handle)";

/** One envelope path per channel, x in buckets. */
function ChannelPaths({ peaks, gainDb }: { peaks: ClipPeaks; gainDb: number }) {
  const paths = useMemo(
    () => peaks.channels.map((channel, band) => waveformPath(channel, band)),
    [peaks.channels],
  );
  // Peaks include the gain they were fetched with; a newer gain (dragged, or not fetched yet) is previewed
  // by scaling each channel around its centre line.
  const scale = 10 ** ((gainDb - peaks.gainDb) / 20);
  return paths.map((d, band) => {
    const centre = String(band + 0.5);
    return (
      <path
        key={band}
        className="clip-waveform-path"
        d={d}
        transform={
          scale === 1 ? undefined : `translate(0 ${centre}) scale(1 ${String(scale)}) translate(0 -${centre})`
        }
      />
    );
  });
}

function Waveform({ peaks, clipLength, gainDb }: { peaks: ClipPeaks; clipLength: number; gainDb: number }) {
  const amplitude = useMemo(() => peakAmplitude(peaks.channels), [peaks.channels]);
  const bands = Math.max(1, peaks.channels.length);
  // The last bucket may reach past the clip end, and older peaks (a resize in flight) may be shorter or
  // longer than the clip: size the drawing by the beats it covers.
  const coveredBeats = peaks.points / peaks.pointsPerBeat;
  return (
    <svg
      className="clip-waveform"
      viewBox={`0 0 ${String(Math.max(1, peaks.points))} ${String(bands)}`}
      preserveAspectRatio="none"
      style={{ width: `${String((coveredBeats / clipLength) * 100)}%` }}
      aria-hidden="true"
      data-testid="clip-waveform"
      data-points={peaks.points}
      data-points-per-beat={peaks.pointsPerBeat}
      data-channels={peaks.channels.length}
      data-peak={amplitude}
    >
      <ChannelPaths peaks={peaks} gainDb={gainDb} />
    </svg>
  );
}

/** The waveform of a looped clip in every repeat (T-219); `peaks` cover one pass of the loop. */
function LoopedWaveform({
  clip,
  loop,
  peaks,
  gainDb,
  pixelsPerBeat,
}: {
  clip: Clip;
  loop: ClipLoop;
  peaks: ClipPeaks;
  gainDb: number;
  pixelsPerBeat: number;
}) {
  const amplitude = useMemo(() => peakAmplitude(peaks.channels), [peaks.channels]);
  // Peaks of a longer loop (the new ones are on their way) must not run into the next repeat.
  const shown = useMemo(
    () => firstPoints(peaks, Math.ceil(loop.length * peaks.pointsPerBeat)),
    [peaks, loop.length],
  );
  const level = useMemo(() => levelOnly(shown), [shown]);
  return (
    <LoopRepeats
      clip={clip}
      loop={loop}
      pixelsPerBeat={pixelsPerBeat}
      rows={Math.max(1, peaks.channels.length)}
      className="clip-waveform clip-repeats"
      data-testid="clip-waveform"
      data-points={peaks.points}
      data-points-per-beat={peaks.pointsPerBeat}
      data-channels={peaks.channels.length}
      data-peak={amplitude}
      pass={(dense) =>
        dense ? (
          // Too narrow for a waveform: a band as high as the loudest part. Its two points span the whole pass.
          <g transform={`scale(${String(loop.length)} 1) translate(-0.5 0)`}>
            <ChannelPaths peaks={level} gainDb={gainDb} />
          </g>
        ) : (
          <g transform={`scale(${String(1 / peaks.pointsPerBeat)} 1)`}>
            <ChannelPaths peaks={shown} gainDb={gainDb} />
          </g>
        )
      }
    />
  );
}

/** Fade-in and fade-out shading and curves (linear fades), in a beats x 0..1 coordinate system. */
function Fades({ length, fadeIn, fadeOut }: { length: number; fadeIn: number; fadeOut: number }) {
  if (fadeIn <= 0 && fadeOut <= 0) return null;
  const l = String(length);
  const fadeOutStart = String(length - fadeOut);
  return (
    <svg
      className="clip-fades"
      viewBox={`0 0 ${l} 1`}
      preserveAspectRatio="none"
      aria-hidden="true"
      data-testid="clip-fades"
    >
      {fadeIn > 0 ? (
        <>
          <path className="clip-fade-area" d={`M0 0H${String(fadeIn)}L0 1Z`} />
          <path className="clip-fade-curve" data-testid="clip-fade-in-curve" d={`M0 1L${String(fadeIn)} 0`} />
        </>
      ) : null}
      {fadeOut > 0 ? (
        <>
          <path className="clip-fade-area" d={`M${fadeOutStart} 0H${l}V1Z`} />
          <path
            className="clip-fade-curve"
            data-testid="clip-fade-out-curve"
            d={`M${fadeOutStart} 0L${l} 1`}
          />
        </>
      ) : null}
    </svg>
  );
}

/** T-132: says that a warped clip does not sound as it should (yet). Nothing while its audio is ready. */
function WarpSign({ warp }: { warp: Clip["warp"] }) {
  if (warp === undefined || warp.state === "ready") return null;
  const failed = warp.state === "failed";
  return (
    <span
      className="clip-warp-sign"
      data-testid="clip-warp-sign"
      data-state={warp.state}
      title={
        failed
          ? `Warp failed: ${warp.error ?? "unknown reason"}. The clip plays at a shifted pitch.`
          : "The audio is being stretched to the project tempo. Until then the clip plays at a shifted pitch."
      }
    >
      {failed ? "\u26A0 Warp failed" : "Stretching\u2026"}
    </span>
  );
}

type Handle = "fade-in" | "fade-out" | "gain";

interface Values {
  fadeIn: number;
  fadeOut: number;
  gainDb: number;
}

interface HandleDrag {
  handle: Handle;
  pointerId: number;
  pressX: number;
  pressY: number;
  start: Values;
  /** Last value sent or queued live. */
  last: Values;
  gesture: LiveGesture<Values, boolean>;
}

function handleOf(element: HTMLElement): Handle | null {
  const handle = element.dataset["clipHandle"];
  return handle === "fade-in" || handle === "fade-out" || handle === "gain" ? handle : null;
}

const sameValues = (a: Values, b: Values): boolean =>
  a.fadeIn === b.fadeIn && a.fadeOut === b.fadeOut && a.gainDb === b.gainDb;

export function AudioClipBody({
  clip,
  peaks,
  pixelsPerBeat,
}: {
  clip: Clip;
  peaks: ClipPeaks | undefined;
  pixelsPerBeat: number;
}) {
  const editing = useContext(ClipEditingContext);
  // Handles only on a selected clip (click it first, as the gain handle sits in the middle of the clip where
  // a press would otherwise start a move) that is wide enough.
  const showHandles =
    editing !== null && editing.selected.has(clip.id) && clip.length * pixelsPerBeat >= MIN_HANDLES_WIDTH_PX;
  const engineValues: Values = {
    fadeIn: clip.fadeIn ?? 0,
    fadeOut: clip.fadeOut ?? 0,
    gainDb: clip.gainDb ?? 0,
  };
  // Values shown during a drag and until a clip snapshot newer than the engine's answer is rendered.
  const mixer = useMixerContext();
  const {
    value: shown,
    preview,
    commit,
  } = usePendingValue<Values>(engineValues, clip, mixer?.snapshots ?? null);
  const drag = useRef<HandleDrag | null>(null);
  // The handle being dragged, for the gain read-out (state: refs are not read during render).
  const [activeHandle, setActiveHandle] = useState<Handle | null>(null);
  // Unmounted while the button is down (e.g. an agent deleted the clip): the started gesture ends now with the
  // last value (one undo step, as AutomationRow does) instead of staying open until the engine's idle timeout.
  useEffect(
    () => () => {
      const current = drag.current;
      drag.current = null;
      current?.gesture.cancel(current.last);
    },
    [],
  );

  /** The values with the dragged fade shortened to what the clip has room for: it may have become shorter, or its other
      fade longer, since the drag began. */
  const fitted = (values: Values, handle: Handle): Values => {
    if (handle === "gain") return values;
    const [dragged, other] =
      handle === "fade-in" ? (["fadeIn", "fadeOut"] as const) : (["fadeOut", "fadeIn"] as const);
    const fade = clampFade(values[dragged], clip.length - FADE_EPSILON, engineValues[other]);
    if (fade === values[dragged]) return values;
    // The engine shortens the fades with the clip. If its fade fills the room already, that value is kept: one that
    // differs in the last digit would be an undo step of its own.
    const full = Math.abs(engineValues[dragged] - fade) <= 3 * FADE_EPSILON;
    return { ...values, [dragged]: full ? engineValues[dragged] : fade };
  };

  const valuesFor = (current: HandleDrag, event: ReactPointerEvent): Values => {
    const { start } = current;
    const deltaBeats = (event.clientX - current.pressX) / pixelsPerBeat;
    if (current.handle === "fade-in") {
      return fitted({ ...start, fadeIn: Math.max(0, start.fadeIn + deltaBeats) }, current.handle);
    }
    if (current.handle === "fade-out") {
      return fitted({ ...start, fadeOut: Math.max(0, start.fadeOut - deltaBeats) }, current.handle);
    }
    const dbPerPixel = event.shiftKey ? FINE_DB_PER_PIXEL : DB_PER_PIXEL;
    return { ...start, gainDb: draggedGain(start.gainDb, event.clientY - current.pressY, dbPerPixel) };
  };

  /** Sends the handle's value (one call; `gesture` makes it a call of a live drag). */
  const call = (values: Values, handle: Handle, gesture?: Gesture): Promise<boolean> => {
    if (editing === null) return Promise.resolve(false);
    return handle === "gain"
      ? editing.setGain(clip.id, values.gainDb, gesture)
      : editing.setFades(
          clip.id,
          handle === "fade-in" ? { fadeIn: values.fadeIn } : { fadeOut: values.fadeOut },
          gesture,
        );
  };

  const send = (values: Values, handle: Handle, gesture?: Gesture): void => {
    if (editing === null) return;
    commit(
      values,
      call(values, handle, gesture).then((ok) => (ok ? values : null)),
    );
  };

  /** Ends a drag whose handle has disappeared, at its last value. */
  const endAtLast = ({ last, handle }: HandleDrag, end: Gesture): void =>
    send(fitted(last, handle), handle, end);
  const latestEnd = useRef(endAtLast);
  useLayoutEffect(() => {
    latestEnd.current = endAtLast;
  });
  // The handles disappear during a drag (the clip became too narrow for them, or was deselected) while the clip stays:
  // the same end, and the clip shows the engine's values again (T-165).
  useLayoutEffect(() => {
    const current = drag.current;
    if (showHandles || current === null) return;
    drag.current = null;
    setActiveHandle(null);
    const end = current.gesture.finish();
    if (end === undefined) preview(null);
    else latestEnd.current(current, end);
  }, [showHandles, preview]);

  // One set of handlers for the three handles; the handle is identified by its data-clip-handle attribute.
  const handleEvents = {
    "aria-hidden": true,
    onPointerDown: (event: ReactPointerEvent<HTMLElement>) => {
      // The handle owns this press: the clip must not start a move and the lane must not clear the selection.
      event.stopPropagation();
      const handle = handleOf(event.currentTarget);
      if (event.button !== 0 || editing === null || handle === null) return;
      event.preventDefault();
      event.currentTarget.setPointerCapture(event.pointerId);
      drag.current = {
        handle,
        pointerId: event.pointerId,
        pressX: event.clientX,
        pressY: event.clientY,
        start: shown,
        last: shown,
        gesture: new LiveGesture((values: Values, gesture: Gesture) => call(values, handle, gesture)),
      };
      preview(shown);
      setActiveHandle(handle);
    },
    onPointerMove: (event: ReactPointerEvent<HTMLElement>) => {
      const current = drag.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      const values = valuesFor(current, event);
      if (sameValues(values, current.last)) return;
      current.last = values;
      preview(values);
      current.gesture.update(values);
    },
    onPointerUp: (event: ReactPointerEvent<HTMLElement>) => {
      const current = drag.current;
      if (current === null || current.pointerId !== event.pointerId) return;
      drag.current = null;
      setActiveHandle(null);
      const values = valuesFor(current, event);
      // A started live gesture is always ended, also when the value came back to where it started.
      const end = current.gesture.finish();
      if (sameValues(values, current.start) && end === undefined) preview(null);
      else send(values, current.handle, end);
    },
    onLostPointerCapture: () => {
      const current = drag.current;
      if (current === null) return;
      drag.current = null;
      current.gesture.cancel(fitted(current.start, current.handle));
      setActiveHandle(null);
      preview(null);
    },
    onDoubleClick: (event: { stopPropagation(): void }) => event.stopPropagation(),
  };

  const fadeInPercent = (shown.fadeIn / clip.length) * 100;
  const fadeOutPercent = (shown.fadeOut / clip.length) * 100;
  const gainPercent = gainLineFraction(shown.gainDb) * 100;
  const gainText = formatGain(shown.gainDb);

  return (
    <div
      className="clip-audio"
      data-testid="clip-audio"
      data-fade-in={shown.fadeIn}
      data-fade-out={shown.fadeOut}
      data-gain-db={shown.gainDb}
    >
      {peaks === undefined ? (
        <span className="clip-audio-placeholder">Audio</span>
      ) : clip.loop !== undefined ? (
        <LoopedWaveform
          clip={clip}
          loop={clip.loop}
          peaks={peaks}
          gainDb={shown.gainDb}
          pixelsPerBeat={pixelsPerBeat}
        />
      ) : (
        <Waveform peaks={peaks} clipLength={clip.length} gainDb={shown.gainDb} />
      )}
      <Fades length={clip.length} fadeIn={shown.fadeIn} fadeOut={shown.fadeOut} />
      <WarpSign warp={clip.warp} />
      <div className="clip-gain-line" style={{ top: `${String(gainPercent)}%` }} aria-hidden="true" />
      {!showHandles ? null : (
        <>
          <div
            className="clip-fade-handle clip-fade-in-handle"
            data-testid="clip-fade-in-handle"
            title={`Fade in: ${shown.fadeIn.toFixed(2)} beats`}
            style={{
              left: `clamp(${HANDLE_INSET}, calc(${String(fadeInPercent)}% - var(--size-clip-handle) / 2), calc(100% - ${HANDLE_INSET} - var(--size-clip-handle)))`,
            }}
            data-clip-handle="fade-in"
            {...handleEvents}
          />
          <div
            className="clip-fade-handle clip-fade-out-handle"
            data-testid="clip-fade-out-handle"
            title={`Fade out: ${shown.fadeOut.toFixed(2)} beats`}
            style={{
              right: `clamp(${HANDLE_INSET}, calc(${String(fadeOutPercent)}% - var(--size-clip-handle) / 2), calc(100% - ${HANDLE_INSET} - var(--size-clip-handle)))`,
            }}
            data-clip-handle="fade-out"
            {...handleEvents}
          />
          <div
            className="clip-gain-handle"
            data-testid="clip-gain-handle"
            title={`Clip gain: ${gainText} (drag up/down, Shift for fine, double-click for 0 dB)`}
            style={{ top: `${String(gainPercent)}%` }}
            data-clip-handle="gain"
            {...handleEvents}
            onDoubleClick={(event) => {
              event.stopPropagation();
              if (shown.gainDb !== 0) send({ ...shown, gainDb: 0 }, "gain");
            }}
          />
          {activeHandle === "gain" ? <span className="clip-gain-label">{gainText}</span> : null}
        </>
      )}
    </div>
  );
}
