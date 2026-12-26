// Mixer section of a track header (T-055), Ableton-like: mute and solo buttons, a volume slider with a dB
// readout, a pan knob and a stereo level meter. Values come from the Track snapshot (project.get /
// project.changed), changes go through the mixer commands (useMixer), one undo step per gesture. How the slider and
// the knobs are dragged, typed into, reset and used from the keyboard is the same for every control of the UI and
// lives in controls/ValueControl (T-161). Every keydown counts as a key press, auto-repeats too: holding an arrow
// moves the control step by step and each step is one undo step. Nothing is sent when the target equals the value
// the control shows (which may be a sent value the engine has not reported yet), so the no-op check always agrees
// with what the user sees.
//
// T-056 reuses the same controls in the mixer view's channel strips (MixerView): they act on a
// MixerChannel (a track or the master), take a test id prefix, and the send knob (SendKnob) sets the
// level of a track's send to a return track.
import type { Gesture, Track } from "@vibe-daw/schema";
import { memo, useEffect, useRef } from "react";
import type { ValueScale } from "../controls/useValueDrag";
import { ValueKnob, ValueSlider } from "../controls/ValueControl";
import { type StereoLevels, decayedLevel, SILENT_LEVELS } from "../mixer/meterStore";
import {
  describePan,
  formatPan,
  formatVolumeDb,
  meterFraction,
  METER_FLOOR_DB,
  PAN_MAX,
  PAN_MIN,
  PAN_TEXT_HINT,
  parsePan,
  parseVolumeDb,
  positionToVolumeDb,
  roundPan,
  roundVolumeDb,
  VOLUME_MAX_DB,
  VOLUME_MIN_DB,
  VOLUME_TEXT_HINT,
  volumeDbToPosition,
} from "../mixer/mixerScale";
import { type Mixer, useMixerContext, usePendingValue } from "../mixer/useMixer";

/** Keyboard ranges: volume and sends in dB; pan where 0.02 is one Ableton pan unit. */
const VOLUME_KEYS = { min: VOLUME_MIN_DB, max: VOLUME_MAX_DB, step: 1, fine: 0.1, page: 6 };
const PAN_KEYS = { min: PAN_MIN, max: PAN_MAX, step: 0.02, fine: 0.01, page: 0.2 };
/** Vertical pixels for the whole range of a pan or send knob. */
const KNOB_DRAG_PX = 200;

const VOLUME_SCALE: ValueScale = {
  toPosition: volumeDbToPosition,
  toValue: (position) => roundVolumeDb(positionToVolumeDb(position)),
};
const PAN_SCALE: ValueScale = {
  toPosition: (pan) => (pan - PAN_MIN) / (PAN_MAX - PAN_MIN),
  toValue: (position) => roundPan(PAN_MIN + position * (PAN_MAX - PAN_MIN)),
};

/** From -inf one step up goes to the bottom of the usable range rather than to -99 dB. */
const volumeKeyValue = (next: number, from: number): number =>
  roundVolumeDb(from <= VOLUME_MIN_DB && next > from ? Math.max(next, -60) : next);

const spokenVolume = (text: string): string => (text === "-inf dB" ? "minus infinity dB" : text);

/** Applies typed text: `parse` reads it, `hint` tells what is accepted when it cannot. */
async function applyTyped(
  typed: string,
  parse: (text: string) => number | null,
  hint: string,
  apply: (value: number) => Promise<unknown>,
): Promise<string | null> {
  const value = parse(typed);
  if (value === null) return hint;
  await apply(value); // a failure is reported by the mixer
  return null;
}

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

export function VolumeSlider({ channel, snapshot, mixer, testIdPrefix }: ChannelControlProps) {
  const enabled = mixer?.canEdit === true;
  const { value, preview, commit } = usePendingValue(channel.volumeDb, snapshot, mixer?.snapshots ?? null);
  const change = async (volumeDb: number, gesture?: Gesture): Promise<void> => {
    if (mixer === null || !enabled) return;
    const sent = mixer.actions.setVolume(channel.id, volumeDb, gesture);
    commit(volumeDb, sent);
    await sent;
  };
  const send = (volumeDb: number, gesture?: Gesture): void => void change(volumeDb, gesture);
  const text = formatVolumeDb(value);
  return (
    <ValueSlider
      label={`${channel.name} volume`}
      value={value}
      text={text}
      spokenText={spokenVolume(text)}
      title="Volume: drag (Shift = fine), click the number to type, double-click for 0 dB"
      testId={`${testIdPrefix}-volume-${channel.id}`}
      enabled={enabled}
      scale={VOLUME_SCALE}
      keys={VOLUME_KEYS}
      keyValue={volumeKeyValue}
      onReset={() => {
        if (value !== 0) send(0);
      }}
      preview={preview}
      commit={send}
      live={
        mixer === null
          ? undefined
          : (volumeDb, gesture) => mixer.actions.setVolume(channel.id, volumeDb, gesture)
      }
      onText={(typed) =>
        applyTyped(typed, parseVolumeDb, VOLUME_TEXT_HINT, async (volumeDb) => {
          if (volumeDb !== value) await change(volumeDb);
        })
      }
      onRefused={(message) => mixer?.actions.reportError(message)}
    />
  );
}

export function PanKnob({
  channel,
  snapshot,
  mixer,
  testIdPrefix,
  showNumber,
}: ChannelControlProps & {
  /** Shows the pan as a number next to the knob; the narrow track header shows it only while typing. */
  showNumber: boolean;
}) {
  const enabled = mixer?.canEdit === true;
  const { value, preview, commit } = usePendingValue(channel.pan, snapshot, mixer?.snapshots ?? null);
  const change = async (pan: number, gesture?: Gesture): Promise<void> => {
    if (mixer === null || !enabled) return;
    const sent = mixer.actions.setPan(channel.id, pan, gesture);
    commit(pan, sent);
    await sent;
  };
  const send = (pan: number, gesture?: Gesture): void => void change(pan, gesture);
  const text = formatPan(value);
  return (
    <ValueKnob
      label={`${channel.name} pan`}
      value={value}
      text={text}
      spokenText={describePan(value)}
      title={`Pan ${text}: drag up/down (Shift = fine), click${showNumber ? " the number" : ""} to type, double-click to centre`}
      testId={`${testIdPrefix}-pan-${channel.id}`}
      enabled={enabled}
      scale={PAN_SCALE}
      travelPx={KNOB_DRAG_PX}
      origin={0.5}
      showNumber={showNumber}
      keys={PAN_KEYS}
      keyValue={roundPan}
      onReset={() => {
        if (value !== 0) send(0);
      }}
      preview={preview}
      commit={send}
      live={mixer === null ? undefined : (pan, gesture) => mixer.actions.setPan(channel.id, pan, gesture)}
      onText={(typed) =>
        applyTyped(typed, parsePan, PAN_TEXT_HINT, async (pan) => {
          if (pan !== value) await change(pan);
        })
      }
      onRefused={(message) => mixer?.actions.reportError(message)}
    />
  );
}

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
  const change = async (levelDb: number, gesture?: Gesture): Promise<void> => {
    if (mixer === null || !enabled) return;
    const added = gesture !== undefined && addedBy.current === gesture.id;
    const sent = mixer.actions.setSendLevel(track.id, returnTrack.id, levelDb, exists || added, gesture);
    commit(levelDb, sent);
    await sent;
  };
  const send = (levelDb: number, gesture?: Gesture): void => void change(levelDb, gesture);
  const text = formatVolumeDb(value);
  return (
    <div className="mixer-send">
      <span className="mixer-send-label" aria-hidden="true" title={returnTrack.name}>
        {label}
      </span>
      <ValueKnob
        label={`${track.name} send to ${returnTrack.name}`}
        value={value}
        text={text}
        numberText={value <= VOLUME_MIN_DB ? "-inf" : value.toFixed(1)}
        spokenText={spokenVolume(text)}
        title={`Send to ${returnTrack.name}: ${text}. Drag up/down (Shift = fine), click the number to type, double-click for -inf`}
        testId={`mixer-send-${track.id}-${returnTrack.id}`}
        enabled={enabled}
        scale={VOLUME_SCALE}
        travelPx={KNOB_DRAG_PX}
        origin={0}
        showNumber
        keys={VOLUME_KEYS}
        keyValue={volumeKeyValue}
        onReset={() => {
          if (value !== VOLUME_MIN_DB) send(VOLUME_MIN_DB);
        }}
        preview={preview}
        commit={send}
        live={
          mixer === null
            ? undefined
            : (levelDb, gesture) => {
                const creates = gesture.phase === "begin" && !exists;
                if (creates) addedBy.current = gesture.id;
                return mixer.actions.setSendLevel(track.id, returnTrack.id, levelDb, !creates, gesture);
              }
        }
        onText={(typed) =>
          applyTyped(typed, parseVolumeDb, VOLUME_TEXT_HINT, async (levelDb) => {
            if (levelDb !== value) await change(levelDb);
          })
        }
        onRefused={(message) => mixer?.actions.reportError(message)}
      />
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
      <PanKnob channel={track} snapshot={track} mixer={mixer} testIdPrefix="track" showNumber={false} />
    </div>
  );
});

/** The header's level meter (right edge). */
export const TrackLevelMeter = memo(function TrackLevelMeter({ trackId }: { trackId: string }) {
  return <LevelMeter trackId={trackId} mixer={useMixerContext()} testIdPrefix="track" />;
});
