// Track header recording controls (T-075), as in Ableton Live's track I/O: the arm button next to mute and
// solo, and the input and monitor selectors in the mixer row. Audio and MIDI tracks only (return tracks
// and groups have no input). Values come from the Track snapshot; changes are track.* commands (useTrackRecording).
import type { Track, TrackMonitor } from "@vibe-daw/schema";
import { memo, useMemo } from "react";
import { inputKey, inputOptions } from "./inputOptions";
import { useTrackRecordingContext } from "./useTrackRecording";

/** Keeps controls inside the header from starting the header's select / drag / rename gestures. */
const stopHeaderGesture = (event: { stopPropagation(): void }): void => event.stopPropagation();

const MONITOR_LABELS: Record<TrackMonitor, string> = { auto: "Auto", in: "In", off: "Off" };
const MONITOR_TITLES: Record<TrackMonitor, string> = {
  auto: "Auto: hear the input while the track is armed",
  in: "In: always hear the input",
  off: "Off: never hear the input (recording still works)",
};

export const TrackArmButton = memo(function TrackArmButton({ track }: { track: Track }) {
  const recording = useTrackRecordingContext();
  if (track.kind === "return" || track.kind === "group") return null;
  const hasInput = track.input !== undefined;
  const title = !hasInput
    ? "Arm for recording (choose an input first)"
    : track.armed
      ? "Disarm (stop recording on this track)"
      : "Arm for recording";
  return (
    <button
      type="button"
      className="track-arm"
      aria-label={`Arm ${track.name}`}
      aria-pressed={track.armed}
      title={title}
      data-testid={`track-arm-${track.id}`}
      disabled={recording === null || !recording.canEdit || (!hasInput && !track.armed)}
      onPointerDown={stopHeaderGesture}
      onDoubleClick={stopHeaderGesture}
      onKeyDown={stopHeaderGesture}
      onClick={() => recording?.setArmed(track.id, !track.armed)}
    >
      <svg viewBox="0 0 10 10" aria-hidden="true">
        <circle cx="5" cy="5" r="3.5" />
      </svg>
    </button>
  );
});

export const TrackIoControls = memo(function TrackIoControls({ track }: { track: Track }) {
  const recording = useTrackRecordingContext();
  const devices = recording?.devices ?? null;
  const options = useMemo(() => inputOptions(track, devices), [track, devices]);
  if (track.kind === "return" || track.kind === "group") return null;
  const disabled = recording === null || !recording.canEdit;
  const current = inputKey(track.input);
  const currentOption = options.find((option) => option.value === current);
  const unavailable = track.input !== undefined && !track.input.available;
  return (
    <>
      <select
        className="track-input"
        aria-label={`Input of ${track.name}`}
        title={`Input: ${currentOption?.fullLabel ?? "No input"}${unavailable ? " (not available on this device)" : ""}`}
        data-testid={`track-input-${track.id}`}
        data-unavailable={unavailable || undefined}
        disabled={disabled}
        value={current}
        onPointerDown={(event) => {
          event.stopPropagation();
          recording?.refreshDevices();
        }}
        onFocus={() => recording?.refreshDevices()}
        onDoubleClick={stopHeaderGesture}
        onKeyDown={stopHeaderGesture}
        onChange={(event) => {
          const option = options.find((candidate) => candidate.value === event.currentTarget.value);
          if (option !== undefined) recording?.setInput(track.id, option.choice);
        }}
      >
        {options.map((option) => (
          <option key={option.value} value={option.value}>
            {option.available ? option.label : `${option.label} (unavailable)`}
          </option>
        ))}
      </select>
      <select
        className="track-monitor"
        aria-label={`Monitor of ${track.name}`}
        title={`Monitor ${MONITOR_TITLES[track.monitor]}`}
        data-testid={`track-monitor-${track.id}`}
        disabled={disabled}
        value={track.monitor}
        onPointerDown={stopHeaderGesture}
        onDoubleClick={stopHeaderGesture}
        onKeyDown={stopHeaderGesture}
        onChange={(event) => recording?.setMonitor(track.id, event.currentTarget.value as TrackMonitor)}
      >
        {(Object.keys(MONITOR_LABELS) as TrackMonitor[]).map((mode) => (
          <option key={mode} value={mode}>
            {MONITOR_LABELS[mode]}
          </option>
        ))}
      </select>
    </>
  );
});
