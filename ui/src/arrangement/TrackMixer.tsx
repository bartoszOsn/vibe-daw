// Mixer section of a track header (T-055), Ableton-like: mute and solo buttons, a volume slider with a dB
// readout, a pan knob and a stereo level meter. Values come from the Track snapshot (project.get /
// project.changed), changes go through the mixer commands (useMixer), one command per gesture (= one undo
// step): a drag sends its value on release, a double-click resets (0 dB / centre), each key press sends
// one step. Keyboard: the slider and knob are focusable ARIA sliders (arrows, Shift = fine, Page keys,
// Home/End, Delete = reset). Every keydown counts as a key press, auto-repeats too: holding an arrow
// moves the control step by step and each step is one undo step (like separate presses). Nothing is
// sent when the target equals the value the control shows (which may be a sent value the engine has not
// reported yet), so the no-op check always agrees with what the user sees.
import type { Track } from "@vibe-daw/schema";
import {
  type CSSProperties,
  type KeyboardEvent as ReactKeyboardEvent,
  type PointerEvent as ReactPointerEvent,
  memo,
  useEffect,
  useRef,
} from "react";
import { type StereoLevels, decayedLevel, SILENT_LEVELS } from "../mixer/meterStore";
import {
  describePan,
  formatPan,
  formatVolumeDb,
  meterFraction,
  METER_FLOOR_DB,
  PAN_MAX,
  PAN_MIN,
  positionToVolumeDb,
  roundPan,
  roundVolumeDb,
  VOLUME_MAX_DB,
  VOLUME_MIN_DB,
  volumeDbToPosition,
} from "../mixer/mixerScale";
import { type Mixer, useMixerContext, usePendingValue } from "../mixer/useMixer";

/** Volume keyboard steps in dB. */
const VOLUME_STEP_DB = 1;
const VOLUME_FINE_STEP_DB = 0.1;
const VOLUME_PAGE_STEP_DB = 6;
/** Pan keyboard steps (0.02 = one Ableton pan unit). */
const PAN_STEP = 0.02;
const PAN_FINE_STEP = 0.01;
const PAN_PAGE_STEP = 0.2;
/** Pan drag: vertical pixels for the whole range (-1 to 1); Shift drags ten times finer. */
const PAN_DRAG_PX = 200;
const FINE_DRAG_FACTOR = 0.1;

/** Keeps controls inside the header from starting the header's select / drag / rename gestures. */
const stopHeaderGesture = (event: { stopPropagation(): void }): void => event.stopPropagation();

/**
 * Keyboard target value of a slider key, or null if the key is not a slider key. `step` is the arrow
 * step (fine with Shift), `page` the Page Up/Down step; Delete/Backspace reset to `reset`.
 */
function sliderKeyValue(
  event: ReactKeyboardEvent,
  value: number,
  range: { min: number; max: number; step: number; fine: number; page: number; reset: number },
): number | null {
  if (event.ctrlKey || event.metaKey || event.altKey) return null;
  const step = event.shiftKey ? range.fine : range.step;
  switch (event.key) {
    case "ArrowUp":
    case "ArrowRight":
      return Math.min(range.max, value + step);
    case "ArrowDown":
    case "ArrowLeft":
      return Math.max(range.min, value - step);
    case "PageUp":
      return Math.min(range.max, value + range.page);
    case "PageDown":
      return Math.max(range.min, value - range.page);
    case "Home":
      return range.min;
    case "End":
      return range.max;
    case "Delete":
    case "Backspace":
      return range.reset;
    default:
      return null;
  }
}

interface DragState {
  pointerId: number;
  startX: number;
  startY: number;
  startValue: number;
  moved: boolean;
  value: number;
}

/**
 * Pointer drag shared by the volume slider and the pan knob: `valueAt` maps the pointer travel to a value;
 * the value is previewed while dragging and sent once on release (nothing is sent for a click).
 */
function useValueDrag({
  value,
  enabled,
  valueAt,
  preview,
  commit,
}: {
  value: number;
  enabled: boolean;
  valueAt: (drag: DragState, event: ReactPointerEvent<HTMLElement>) => number;
  preview: (value: number | null) => void;
  commit: (value: number) => void;
}) {
  const drag = useRef<DragState | null>(null);
  return {
    onPointerDown: (event: ReactPointerEvent<HTMLElement>) => {
      stopHeaderGesture(event);
      if (event.button !== 0 || !enabled) return;
      event.preventDefault(); // no text selection; focus is set below
      event.currentTarget.focus();
      event.currentTarget.setPointerCapture(event.pointerId);
      drag.current = {
        pointerId: event.pointerId,
        startX: event.clientX,
        startY: event.clientY,
        startValue: value,
        moved: false,
        value,
      };
    },
    onPointerMove: (event: ReactPointerEvent<HTMLElement>) => {
      const state = drag.current;
      if (state === null || state.pointerId !== event.pointerId) return;
      if (!state.moved && event.clientX === state.startX && event.clientY === state.startY) return;
      state.moved = true;
      state.value = valueAt(state, event);
      preview(state.value);
    },
    onPointerUp: (event: ReactPointerEvent<HTMLElement>) => {
      stopHeaderGesture(event);
      const state = drag.current;
      if (state === null || state.pointerId !== event.pointerId) return;
      drag.current = null;
      if (state.moved && state.value !== state.startValue) commit(state.value);
      else preview(null);
    },
    onPointerCancel: () => {
      drag.current = null;
      preview(null);
    },
  };
}

function VolumeSlider({ track, mixer }: { track: Track; mixer: Mixer | null }) {
  const enabled = mixer?.canEdit === true;
  const { value, preview, commit } = usePendingValue(track.volumeDb, track, mixer?.snapshots ?? null);
  // The drag compares with its start value itself; keys and double-click compare with the shown value.
  const send = (volumeDb: number): void => {
    if (mixer === null || !enabled) return;
    commit(volumeDb, mixer.actions.setVolume(track.id, volumeDb));
  };
  const sendChange = (volumeDb: number): void => {
    if (volumeDb !== value) send(volumeDb);
  };
  const drag = useValueDrag({
    value,
    enabled,
    valueAt: (state, event) => {
      // Relative drag: the slider's width is the whole fader travel; Shift is ten times finer.
      const width = event.currentTarget.getBoundingClientRect().width || 1;
      const factor = event.shiftKey ? FINE_DRAG_FACTOR : 1;
      const position =
        volumeDbToPosition(state.startValue) + ((event.clientX - state.startX) / width) * factor;
      return roundVolumeDb(positionToVolumeDb(position));
    },
    preview,
    commit: send,
  });
  const text = formatVolumeDb(value);
  return (
    <div
      className="mixer-volume"
      role="slider"
      tabIndex={enabled ? 0 : -1}
      aria-label={`${track.name} volume`}
      aria-valuemin={VOLUME_MIN_DB}
      aria-valuemax={VOLUME_MAX_DB}
      aria-valuenow={Math.round(value * 100) / 100}
      aria-valuetext={text === "-inf dB" ? "minus infinity dB" : text}
      aria-disabled={!enabled}
      aria-keyshortcuts="Delete"
      data-testid={`track-volume-${track.id}`}
      title="Volume: drag (Shift = fine), double-click for 0 dB"
      style={{ "--mixer-fill": `${String(volumeDbToPosition(value) * 100)}%` } as CSSProperties}
      {...drag}
      onDoubleClick={(event) => {
        stopHeaderGesture(event);
        sendChange(0);
      }}
      onKeyDown={(event) => {
        const next = sliderKeyValue(event, value, {
          min: VOLUME_MIN_DB,
          max: VOLUME_MAX_DB,
          step: VOLUME_STEP_DB,
          fine: VOLUME_FINE_STEP_DB,
          page: VOLUME_PAGE_STEP_DB,
          reset: 0,
        });
        if (next === null) return;
        event.preventDefault();
        event.stopPropagation();
        // From -inf one step up goes to the bottom of the usable range rather than -99 dB.
        sendChange(roundVolumeDb(value <= VOLUME_MIN_DB && next > value ? Math.max(next, -60) : next));
      }}
    >
      <span className="mixer-volume-text">{text}</span>
    </div>
  );
}

/** Knob arc from -135° (hard left) through 0° (centre, straight up) to 135° (hard right). */
const KNOB_SWEEP_DEG = 135;
const KNOB_RADIUS = 7;

function arcXY(angleDeg: number): { x: string; y: string } {
  const radians = ((angleDeg - 90) * Math.PI) / 180;
  return {
    x: (9 + KNOB_RADIUS * Math.cos(radians)).toFixed(2),
    y: (9 + KNOB_RADIUS * Math.sin(radians)).toFixed(2),
  };
}

function arcPoint(angleDeg: number): string {
  const { x, y } = arcXY(angleDeg);
  return `${x} ${y}`;
}

function PanKnob({ track, mixer }: { track: Track; mixer: Mixer | null }) {
  const enabled = mixer?.canEdit === true;
  const { value, preview, commit } = usePendingValue(track.pan, track, mixer?.snapshots ?? null);
  // The drag compares with its start value itself; keys and double-click compare with the shown value.
  const send = (pan: number): void => {
    if (mixer === null || !enabled) return;
    commit(pan, mixer.actions.setPan(track.id, pan));
  };
  const sendChange = (pan: number): void => {
    if (pan !== value) send(pan);
  };
  const drag = useValueDrag({
    value,
    enabled,
    valueAt: (state, event) => {
      // Vertical drag like a hardware knob: up turns right.
      const factor = event.shiftKey ? FINE_DRAG_FACTOR : 1;
      const delta = ((state.startY - event.clientY) / PAN_DRAG_PX) * (PAN_MAX - PAN_MIN) * factor;
      return roundPan(state.startValue + delta);
    },
    preview,
    commit: send,
  });
  const angle = value * KNOB_SWEEP_DEG;
  const pointer = arcXY(angle);
  return (
    <div
      className="mixer-pan"
      role="slider"
      tabIndex={enabled ? 0 : -1}
      aria-label={`${track.name} pan`}
      aria-valuemin={PAN_MIN}
      aria-valuemax={PAN_MAX}
      aria-valuenow={value}
      aria-valuetext={describePan(value)}
      aria-disabled={!enabled}
      aria-keyshortcuts="Delete"
      data-testid={`track-pan-${track.id}`}
      title={`Pan ${formatPan(value)}: drag up/down (Shift = fine), double-click to centre`}
      {...drag}
      onDoubleClick={(event) => {
        stopHeaderGesture(event);
        sendChange(0);
      }}
      onKeyDown={(event) => {
        const next = sliderKeyValue(event, value, {
          min: PAN_MIN,
          max: PAN_MAX,
          step: PAN_STEP,
          fine: PAN_FINE_STEP,
          page: PAN_PAGE_STEP,
          reset: 0,
        });
        if (next === null) return;
        event.preventDefault();
        event.stopPropagation();
        sendChange(roundPan(next));
      }}
    >
      <svg viewBox="0 0 18 18" width="18" height="18" aria-hidden="true">
        <path
          className="mixer-pan-track"
          d={`M ${arcPoint(-KNOB_SWEEP_DEG)} A ${String(KNOB_RADIUS)} ${String(KNOB_RADIUS)} 0 1 1 ${arcPoint(KNOB_SWEEP_DEG)}`}
        />
        {angle === 0 ? null : (
          <path
            className="mixer-pan-value"
            d={`M ${arcPoint(0)} A ${String(KNOB_RADIUS)} ${String(KNOB_RADIUS)} 0 0 ${angle > 0 ? 1 : 0} ${arcPoint(angle)}`}
          />
        )}
        <line className="mixer-pan-pointer" x1="9" y1="9" x2={pointer.x} y2={pointer.y} />
      </svg>
    </div>
  );
}

/**
 * Stereo peak meter. Animated outside React: on every mixer.meters message (and on each frame while a
 * level is still falling) the bar heights are written straight to the DOM; with no messages the levels
 * fall to the floor on their own.
 */
function LevelMeter({ trackId, mixer }: { trackId: string; mixer: Mixer | null }) {
  const leftRef = useRef<HTMLDivElement>(null);
  const rightRef = useRef<HTMLDivElement>(null);
  useEffect(() => {
    if (mixer === null) return;
    const store = mixer.meters;
    let shown: [number, number] = [SILENT_LEVELS[0], SILENT_LEVELS[1]];
    const written: (string | null)[] = [null, null];
    let lastFrame = performance.now();
    let frame: number | null = null;
    const draw = (): void => {
      const now = performance.now();
      const target: StereoLevels = store.trackLevels(trackId, now);
      const elapsed = now - lastFrame;
      lastFrame = now;
      shown = [decayedLevel(shown[0], target[0], elapsed), decayedLevel(shown[1], target[1], elapsed)];
      const bars = [leftRef.current, rightRef.current];
      bars.forEach((bar, channel) => {
        if (bar === null) return;
        const level = shown[channel] ?? METER_FLOOR_DB;
        // Only real changes touch the DOM (a silent track stays untouched during playback).
        const height = `${String(meterFraction(level) * 100)}%`;
        const levelText = level.toFixed(1);
        if (written[channel] === levelText) return;
        written[channel] = levelText;
        bar.style.height = height;
        bar.dataset["levelDb"] = levelText;
      });
      // Keep animating while anything is visible or still above its target.
      const idle = shown.every((level) => level <= METER_FLOOR_DB);
      frame = idle ? null : requestAnimationFrame(draw);
    };
    const wake = (): void => {
      if (frame !== null) return;
      lastFrame = performance.now();
      frame = requestAnimationFrame(draw);
    };
    const unsubscribe = store.subscribe(wake);
    wake();
    return () => {
      unsubscribe();
      if (frame !== null) cancelAnimationFrame(frame);
    };
  }, [trackId, mixer]);
  return (
    <div className="mixer-meter" role="img" aria-label="Level meter" data-testid={`track-meter-${trackId}`}>
      <div className="mixer-meter-channel">
        <div className="mixer-meter-fill" ref={leftRef} data-testid={`track-meter-left-${trackId}`} />
      </div>
      <div className="mixer-meter-channel">
        <div className="mixer-meter-fill" ref={rightRef} data-testid={`track-meter-right-${trackId}`} />
      </div>
    </div>
  );
}

/**
 * A mute or solo toggle; it lights up while on. It toggles from the shown state, which includes a state
 * it sent that the engine has not reported yet, so two quick clicks always end where the user expects.
 */
function MixerToggle({ kind, track, mixer }: { kind: "mute" | "solo"; track: Track; mixer: Mixer | null }) {
  const enabled = mixer?.canEdit === true;
  const engineOn = kind === "mute" ? track.muted : track.soloed;
  const { value: on, commit } = usePendingValue(engineOn, track, mixer?.snapshots ?? null);
  const label = kind === "mute" ? "Mute" : "Solo";
  return (
    <button
      type="button"
      className={`mixer-toggle mixer-${kind}`}
      aria-label={`${label} ${track.name}`}
      aria-pressed={on}
      disabled={!enabled}
      title={on ? `Un${kind}` : label}
      data-testid={`track-${kind}-${track.id}`}
      onPointerDown={stopHeaderGesture}
      onDoubleClick={stopHeaderGesture}
      onClick={() => {
        if (mixer === null || !enabled) return;
        const next = !on;
        commit(
          next,
          kind === "mute" ? mixer.actions.setMute(track.id, next) : mixer.actions.setSolo(track.id, next),
        );
      }}
    >
      {kind === "mute" ? "M" : "S"}
    </button>
  );
}

/** Mute and solo toggles. */
function MuteSolo({ track, mixer }: { track: Track; mixer: Mixer | null }) {
  return (
    <>
      <MixerToggle kind="mute" track={track} mixer={mixer} />
      <MixerToggle kind="solo" track={track} mixer={mixer} />
    </>
  );
}

/** The header's mute/solo buttons (title row). */
export const TrackMuteSolo = memo(function TrackMuteSolo({ track }: { track: Track }) {
  return <MuteSolo track={track} mixer={useMixerContext()} />;
});

/** The header's volume slider and pan knob (second row). */
export const TrackMixerControls = memo(function TrackMixerControls({ track }: { track: Track }) {
  const mixer = useMixerContext();
  return (
    <div className="track-mixer" role="group" aria-label={`${track.name} mixer`}>
      <VolumeSlider track={track} mixer={mixer} />
      <PanKnob track={track} mixer={mixer} />
    </div>
  );
});

/** The header's level meter (right edge). */
export const TrackLevelMeter = memo(function TrackLevelMeter({ trackId }: { trackId: string }) {
  return <LevelMeter trackId={trackId} mixer={useMixerContext()} />;
});
