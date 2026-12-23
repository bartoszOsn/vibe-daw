// Mixer section of a track header (T-055), Ableton-like: mute and solo buttons, a volume slider with a dB
// readout, a pan knob and a stereo level meter. Values come from the Track snapshot (project.get /
// project.changed), changes go through the mixer commands (useMixer), one undo step per gesture: a drag
// sends its value live while it moves (T-101, rate-limited gesture calls, so the change is audible at
// once) and the engine records the whole drag as one step; a double-click resets (0 dB / centre), each key
// press sends one step. Keyboard: the slider and knob are focusable ARIA sliders (arrows, Shift = fine, Page keys,
// Home/End, Delete = reset). Every keydown counts as a key press, auto-repeats too: holding an arrow
// moves the control step by step and each step is one undo step (like separate presses). Nothing is
// sent when the target equals the value the control shows (which may be a sent value the engine has not
// reported yet), so the no-op check always agrees with what the user sees.
//
// T-056 reuses the same controls in the mixer view's channel strips (MixerView): they act on a
// MixerChannel (a track or the master), take a test id prefix, and the send knob (SendKnob) sets the
// level of a track's send to a return track. T-054's device parameter sliders reuse the drag (useValueDrag)
// and keyboard (sliderKeyValue) logic.
import type { Gesture, Track } from "@vibe-daw/schema";
import {
  type CSSProperties,
  type KeyboardEvent as ReactKeyboardEvent,
  type PointerEvent as ReactPointerEvent,
  memo,
  useEffect,
  useRef,
} from "react";
import { type GestureSender, LiveGesture } from "../engine/liveGesture";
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

/** What the volume slider, pan knob and meter act on: a track or the master (id "master"). */
export interface MixerChannel {
  id: string;
  name: string;
  volumeDb: number;
  pan: number;
}

/** Common props of the channel controls. */
interface ChannelControlProps {
  channel: MixerChannel;
  /** The snapshot object the channel's values came from (the Track, or project.master). */
  snapshot: object;
  mixer: Mixer | null;
  /** Prefix of the data-testid ("track" in the headers, "mixer" in the mixer view). */
  testIdPrefix: string;
}

/** Keeps controls inside the header from starting the header's select / drag / rename gestures. */
const stopHeaderGesture = (event: { stopPropagation(): void }): void => event.stopPropagation();

/**
 * Keyboard target value of a slider key, or null if the key is not a slider key. `step` is the arrow
 * step (fine with Shift), `page` the Page Up/Down step; Delete/Backspace reset to `reset`.
 */
export function sliderKeyValue(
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

export interface DragState {
  pointerId: number;
  startX: number;
  startY: number;
  startValue: number;
  moved: boolean;
  value: number;
  /** The live gesture of the drag (T-101), null for a drag that sends only on release. */
  gesture: LiveGesture<number, unknown> | null;
}

/**
 * Pointer drag shared by the volume slider, the pan and send knobs and the device parameter sliders:
 * `valueAt` maps the pointer travel to a value; the value is previewed while dragging. With `live`, every
 * move is also sent at once as a gesture call (T-101, rate-limited, see LiveGesture), and the release
 * commits the final value with the gesture's "end" (one undo step for the whole drag); without it, the
 * value is sent once on release. Nothing is sent for a click.
 */
export function useValueDrag({
  value,
  enabled,
  valueAt,
  preview,
  commit,
  live,
}: {
  value: number;
  enabled: boolean;
  valueAt: (drag: DragState, event: ReactPointerEvent<HTMLElement>) => number;
  preview: (value: number | null) => void;
  /** Sends the final value; `gesture` (phase "end") closes the live gesture if one was started. */
  commit: (value: number, gesture?: Gesture) => void;
  /** Sends one live gesture call ("begin"/"update"). */
  live?: GestureSender<number, unknown> | undefined;
}) {
  const drag = useRef<DragState | null>(null);
  // Unmounted while the button is down (e.g. the mixer hidden with Ctrl+Alt+M, or an agent deleted the track):
  // the started gesture ends now with the last value (one undo step, as AutomationRow does), so it does not stay
  // open, and swallow the undo shortcuts, until the engine closes it after its idle timeout.
  useEffect(
    () => () => {
      const state = drag.current;
      drag.current = null;
      state?.gesture?.cancel(state.value);
    },
    [],
  );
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
        gesture: live === undefined ? null : new LiveGesture(live),
      };
    },
    onPointerMove: (event: ReactPointerEvent<HTMLElement>) => {
      const state = drag.current;
      if (state === null || state.pointerId !== event.pointerId) return;
      if (!state.moved && event.clientX === state.startX && event.clientY === state.startY) return;
      state.moved = true;
      const next = valueAt(state, event);
      if (next === state.value) return;
      state.value = next;
      preview(next);
      state.gesture?.update(next);
    },
    onPointerUp: (event: ReactPointerEvent<HTMLElement>) => {
      stopHeaderGesture(event);
      const state = drag.current;
      if (state === null || state.pointerId !== event.pointerId) return;
      drag.current = null;
      // A started gesture is always ended, also when the value came back to where it started.
      const end = state.gesture?.finish();
      if (state.moved && (state.value !== state.startValue || end !== undefined)) commit(state.value, end);
      else preview(null);
    },
    onPointerCancel: () => {
      const state = drag.current;
      drag.current = null;
      state?.gesture?.cancel(state.startValue);
      preview(null);
    },
  };
}

export function VolumeSlider({ channel, snapshot, mixer, testIdPrefix }: ChannelControlProps) {
  const enabled = mixer?.canEdit === true;
  const { value, preview, commit } = usePendingValue(channel.volumeDb, snapshot, mixer?.snapshots ?? null);
  // The drag compares with its start value itself; keys and double-click compare with the shown value.
  const send = (volumeDb: number, gesture?: Gesture): void => {
    if (mixer === null || !enabled) return;
    commit(volumeDb, mixer.actions.setVolume(channel.id, volumeDb, gesture));
  };
  const sendChange = (volumeDb: number): void => {
    if (volumeDb !== value) send(volumeDb);
  };
  const drag = useValueDrag({
    live:
      mixer === null
        ? undefined
        : (volumeDb, gesture) => mixer.actions.setVolume(channel.id, volumeDb, gesture),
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
      aria-label={`${channel.name} volume`}
      aria-valuemin={VOLUME_MIN_DB}
      aria-valuemax={VOLUME_MAX_DB}
      aria-valuenow={Math.round(value * 100) / 100}
      aria-valuetext={text === "-inf dB" ? "minus infinity dB" : text}
      aria-disabled={!enabled}
      aria-keyshortcuts="Delete"
      data-testid={`${testIdPrefix}-volume-${channel.id}`}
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

/** Knob face: the full arc, the value arc from `fromDeg` to `angleDeg` and a pointer at `angleDeg`. */
function KnobFace({ fromDeg, angleDeg }: { fromDeg: number; angleDeg: number }) {
  const sweep = angleDeg - fromDeg;
  const pointer = arcXY(angleDeg);
  const radius = String(KNOB_RADIUS);
  return (
    <svg viewBox="0 0 18 18" width="18" height="18" aria-hidden="true">
      <path
        className="mixer-pan-track"
        d={`M ${arcPoint(-KNOB_SWEEP_DEG)} A ${radius} ${radius} 0 1 1 ${arcPoint(KNOB_SWEEP_DEG)}`}
      />
      {sweep === 0 ? null : (
        <path
          className="mixer-pan-value"
          d={`M ${arcPoint(fromDeg)} A ${radius} ${radius} 0 ${Math.abs(sweep) > 180 ? 1 : 0} ${sweep > 0 ? 1 : 0} ${arcPoint(angleDeg)}`}
        />
      )}
      <line className="mixer-pan-pointer" x1="9" y1="9" x2={pointer.x} y2={pointer.y} />
    </svg>
  );
}

export function PanKnob({ channel, snapshot, mixer, testIdPrefix }: ChannelControlProps) {
  const enabled = mixer?.canEdit === true;
  const { value, preview, commit } = usePendingValue(channel.pan, snapshot, mixer?.snapshots ?? null);
  // The drag compares with its start value itself; keys and double-click compare with the shown value.
  const send = (pan: number, gesture?: Gesture): void => {
    if (mixer === null || !enabled) return;
    commit(pan, mixer.actions.setPan(channel.id, pan, gesture));
  };
  const sendChange = (pan: number): void => {
    if (pan !== value) send(pan);
  };
  const drag = useValueDrag({
    live: mixer === null ? undefined : (pan, gesture) => mixer.actions.setPan(channel.id, pan, gesture),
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
  return (
    <div
      className="mixer-pan"
      role="slider"
      tabIndex={enabled ? 0 : -1}
      aria-label={`${channel.name} pan`}
      aria-valuemin={PAN_MIN}
      aria-valuemax={PAN_MAX}
      aria-valuenow={value}
      aria-valuetext={describePan(value)}
      aria-disabled={!enabled}
      aria-keyshortcuts="Delete"
      data-testid={`${testIdPrefix}-pan-${channel.id}`}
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
      <KnobFace fromDeg={0} angleDeg={value * KNOB_SWEEP_DEG} />
    </div>
  );
}

/** Send knob drag: vertical pixels for the whole fader travel (-inf to +6 dB). */
const SEND_DRAG_PX = 200;

/**
 * Send level knob (T-056): the level of `track`'s send to `returnTrack`, -inf when the track has no send
 * to it yet. Turning it from there creates the send at the new level (send.add), afterwards it changes
 * the level (send.setLevel). A drag is live (T-101): a drag that creates the send starts its gesture with
 * send.add and continues with send.setLevel; it is still one undo step. The knob follows the volume fader's
 * curve; double-click and Delete set -inf (Ableton's default send level).
 */
export function SendKnob({
  track,
  returnTrack,
  label,
  mixer,
}: {
  track: Track;
  returnTrack: Track;
  /** Short return name shown next to the knob ("A", "B", ...). */
  label: string;
  mixer: Mixer | null;
}) {
  const enabled = mixer?.canEdit === true;
  const existing = track.sends.find((send) => send.returnTrackId === returnTrack.id);
  const { value, pending, preview, commit } = usePendingValue(
    existing?.levelDb ?? VOLUME_MIN_DB,
    track,
    mixer?.snapshots ?? null,
  );
  // A value this knob sent and the engine has not reported yet means the send exists (or is being
  // created): the next gesture must change its level rather than add it again.
  const exists = existing !== undefined || pending;
  // The live gesture whose first call created the send (its later calls change the level).
  const addedBy = useRef<string | null>(null);
  const send = (levelDb: number, gesture?: Gesture): void => {
    if (mixer === null || !enabled) return;
    const added = gesture !== undefined && addedBy.current === gesture.id;
    commit(levelDb, mixer.actions.setSendLevel(track.id, returnTrack.id, levelDb, exists || added, gesture));
  };
  const sendChange = (levelDb: number): void => {
    if (levelDb !== value) send(levelDb);
  };
  const drag = useValueDrag({
    live:
      mixer === null
        ? undefined
        : (levelDb, gesture) => {
            if (gesture.phase === "begin" && !exists) {
              addedBy.current = gesture.id;
              return mixer.actions.setSendLevel(track.id, returnTrack.id, levelDb, false, gesture);
            }
            return mixer.actions.setSendLevel(track.id, returnTrack.id, levelDb, true, gesture);
          },
    value,
    enabled,
    valueAt: (state, event) => {
      const factor = event.shiftKey ? FINE_DRAG_FACTOR : 1;
      const position =
        volumeDbToPosition(state.startValue) + ((state.startY - event.clientY) / SEND_DRAG_PX) * factor;
      return roundVolumeDb(positionToVolumeDb(position));
    },
    preview,
    commit: send,
  });
  const text = formatVolumeDb(value);
  return (
    <div className="mixer-send">
      <span className="mixer-send-label" aria-hidden="true" title={returnTrack.name}>
        {label}
      </span>
      <div
        className="mixer-pan mixer-send-knob"
        role="slider"
        tabIndex={enabled ? 0 : -1}
        aria-label={`${track.name} send to ${returnTrack.name}`}
        aria-valuemin={VOLUME_MIN_DB}
        aria-valuemax={VOLUME_MAX_DB}
        aria-valuenow={Math.round(value * 100) / 100}
        aria-valuetext={text === "-inf dB" ? "minus infinity dB" : text}
        aria-disabled={!enabled}
        aria-keyshortcuts="Delete"
        data-testid={`mixer-send-${track.id}-${returnTrack.id}`}
        data-has-send={existing !== undefined}
        title={`Send to ${returnTrack.name}: ${text}. Drag up/down (Shift = fine), double-click for -inf`}
        {...drag}
        onDoubleClick={(event) => {
          stopHeaderGesture(event);
          sendChange(VOLUME_MIN_DB);
        }}
        onKeyDown={(event) => {
          const next = sliderKeyValue(event, value, {
            min: VOLUME_MIN_DB,
            max: VOLUME_MAX_DB,
            step: VOLUME_STEP_DB,
            fine: VOLUME_FINE_STEP_DB,
            page: VOLUME_PAGE_STEP_DB,
            reset: VOLUME_MIN_DB,
          });
          if (next === null) return;
          event.preventDefault();
          event.stopPropagation();
          sendChange(roundVolumeDb(value <= VOLUME_MIN_DB && next > value ? Math.max(next, -60) : next));
        }}
      >
        <KnobFace
          fromDeg={-KNOB_SWEEP_DEG}
          angleDeg={-KNOB_SWEEP_DEG + volumeDbToPosition(value) * 2 * KNOB_SWEEP_DEG}
        />
      </div>
      <span className="mixer-send-value" aria-hidden="true">
        {value <= VOLUME_MIN_DB ? "-inf" : value.toFixed(1)}
      </span>
    </div>
  );
}

/**
 * Stereo peak meter. Animated outside React: on every mixer.meters message (and on each frame while a
 * level is still falling) the bar heights are written straight to the DOM; with no messages the levels
 * fall to the floor on their own.
 */
export function LevelMeter({
  trackId,
  mixer,
  testIdPrefix,
}: {
  /** Track id, or MASTER_ID for the master meter. */
  trackId: string;
  mixer: Mixer | null;
  testIdPrefix: string;
}) {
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
    <div
      className="mixer-meter"
      role="img"
      aria-label="Level meter"
      data-testid={`${testIdPrefix}-meter-${trackId}`}
    >
      <div className="mixer-meter-channel">
        <div
          className="mixer-meter-fill"
          ref={leftRef}
          data-testid={`${testIdPrefix}-meter-left-${trackId}`}
        />
      </div>
      <div className="mixer-meter-channel">
        <div
          className="mixer-meter-fill"
          ref={rightRef}
          data-testid={`${testIdPrefix}-meter-right-${trackId}`}
        />
      </div>
    </div>
  );
}

/**
 * A mute or solo toggle; it lights up while on. It toggles from the shown state, which includes a state
 * it sent that the engine has not reported yet, so two quick clicks always end where the user expects.
 */
function MixerToggle({
  kind,
  track,
  mixer,
  testIdPrefix,
}: {
  kind: "mute" | "solo";
  track: Track;
  mixer: Mixer | null;
  testIdPrefix: string;
}) {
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
      data-testid={`${testIdPrefix}-${kind}-${track.id}`}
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
export function MuteSolo({
  track,
  mixer,
  testIdPrefix,
}: {
  track: Track;
  mixer: Mixer | null;
  testIdPrefix: string;
}) {
  return (
    <>
      <MixerToggle kind="mute" track={track} mixer={mixer} testIdPrefix={testIdPrefix} />
      <MixerToggle kind="solo" track={track} mixer={mixer} testIdPrefix={testIdPrefix} />
    </>
  );
}

/** The header's mute/solo buttons (title row). */
export const TrackMuteSolo = memo(function TrackMuteSolo({ track }: { track: Track }) {
  return <MuteSolo track={track} mixer={useMixerContext()} testIdPrefix="track" />;
});

/** The header's volume slider and pan knob (second row). */
export const TrackMixerControls = memo(function TrackMixerControls({ track }: { track: Track }) {
  const mixer = useMixerContext();
  return (
    <div className="track-mixer" role="group" aria-label={`${track.name} mixer`}>
      <VolumeSlider channel={track} snapshot={track} mixer={mixer} testIdPrefix="track" />
      <PanKnob channel={track} snapshot={track} mixer={mixer} testIdPrefix="track" />
    </div>
  );
});

/** The header's level meter (right edge). */
export const TrackLevelMeter = memo(function TrackLevelMeter({ trackId }: { trackId: string }) {
  return <LevelMeter trackId={trackId} mixer={useMixerContext()} testIdPrefix="track" />;
});
