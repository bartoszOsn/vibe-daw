// Mixer view (T-056), shown in the bottom panel like the mixer in Ableton Live 12's Arrangement View: one
// channel strip per track (MIDI and audio tracks in arrangement order, then the return tracks), then the
// master strip. A track strip has a send knob per return track (labelled A, B, ... like Ableton), pan,
// a level meter, volume, mute and solo; return strips and groups have no sends; the master
// strip has pan, meter and volume. "Add return track" creates a return (track.create {kind: "return"}).
// "Devices" opens a channel's device chain in the detail view. Everything shown comes from the project
// snapshot, so an agent's changes appear live; the controls are the track header's (TrackMixer), one
// command per gesture.
import type { Master, Project, Track } from "@vibe-daw/schema";
import { memo, useMemo } from "react";
import {
  LevelMeter,
  type MixerChannel,
  MuteSolo,
  PanKnob,
  SendKnob,
  VolumeSlider,
} from "../arrangement/TrackMixer";
import { MASTER_ID } from "./meterStore";
import { returnLabel } from "./mixerScale";
import { type Mixer, useMixerContext } from "./useMixer";

export const MASTER_NAME = "Master";

function DevicesButton({
  name,
  channelId,
  deviceCount,
  onShowDevices,
}: {
  name: string;
  channelId: string;
  deviceCount: number;
  onShowDevices: (channelId: string) => void;
}) {
  return (
    <button
      type="button"
      className="mixer-strip-devices"
      aria-label={`Show ${name} devices`}
      title={`Show the device chain of ${name} in the detail view`}
      data-testid={`mixer-devices-${channelId}`}
      onClick={() => onShowDevices(channelId)}
    >
      FX {deviceCount}
    </button>
  );
}

const TrackStrip = memo(function TrackStrip({
  track,
  returns,
  mixer,
  onShowDevices,
}: {
  track: Track;
  /** All return tracks, in order; a return strip shows empty send rows to keep the strips aligned. */
  returns: readonly Track[];
  mixer: Mixer | null;
  onShowDevices: (channelId: string) => void;
}) {
  // Returns cannot send; sends from groups come with T-123.
  const canSend = track.kind !== "return" && track.kind !== "group";
  return (
    <div
      className="mixer-strip"
      role="group"
      aria-label={`${track.name} channel`}
      data-testid={`mixer-strip-${track.id}`}
      data-kind={track.kind}
    >
      <div className="mixer-strip-name" title={track.name}>
        {track.name}
      </div>
      <div className="mixer-strip-sends">
        {returns.map((returnTrack, index) =>
          canSend ? (
            <SendKnob
              key={returnTrack.id}
              track={track}
              returnTrack={returnTrack}
              label={returnLabel(index)}
              mixer={mixer}
            />
          ) : (
            <div key={returnTrack.id} className="mixer-send mixer-send-empty" aria-hidden="true" />
          ),
        )}
      </div>
      <div className="mixer-strip-row">
        <PanKnob channel={track} snapshot={track} mixer={mixer} testIdPrefix="mixer" />
        <DevicesButton
          name={track.name}
          channelId={track.id}
          deviceCount={track.devices.length}
          onShowDevices={onShowDevices}
        />
      </div>
      <div className="mixer-strip-meter">
        <LevelMeter trackId={track.id} mixer={mixer} testIdPrefix="mixer" />
      </div>
      <VolumeSlider channel={track} snapshot={track} mixer={mixer} testIdPrefix="mixer" />
      <div className="mixer-strip-row mixer-strip-toggles">
        <MuteSolo track={track} mixer={mixer} testIdPrefix="mixer" />
      </div>
    </div>
  );
});

const MasterStrip = memo(function MasterStrip({
  master,
  returnCount,
  mixer,
  onShowDevices,
}: {
  master: Master;
  returnCount: number;
  mixer: Mixer | null;
  onShowDevices: (channelId: string) => void;
}) {
  const channel = useMemo<MixerChannel>(
    () => ({ id: MASTER_ID, name: MASTER_NAME, volumeDb: master.volumeDb, pan: master.pan }),
    [master],
  );
  return (
    <div
      className="mixer-strip mixer-strip-master"
      role="group"
      aria-label={`${MASTER_NAME} channel`}
      data-testid="mixer-strip-master"
    >
      <div className="mixer-strip-name">{MASTER_NAME}</div>
      <div className="mixer-strip-sends" aria-hidden="true">
        {Array.from({ length: returnCount }, (_, index) => (
          <div key={index} className="mixer-send mixer-send-empty" />
        ))}
      </div>
      <div className="mixer-strip-row">
        <PanKnob channel={channel} snapshot={master} mixer={mixer} testIdPrefix="mixer" />
        <DevicesButton
          name={MASTER_NAME}
          channelId={MASTER_ID}
          deviceCount={master.devices.length}
          onShowDevices={onShowDevices}
        />
      </div>
      <div className="mixer-strip-meter">
        <LevelMeter trackId={MASTER_ID} mixer={mixer} testIdPrefix="mixer" />
      </div>
      <VolumeSlider channel={channel} snapshot={master} mixer={mixer} testIdPrefix="mixer" />
      <div className="mixer-strip-row mixer-strip-toggles" />
    </div>
  );
});

export function MixerView({
  project,
  canEdit,
  onAddReturn,
  onShowDevices,
}: {
  project: Project | null;
  canEdit: boolean;
  onAddReturn: () => void;
  /** Opens the device chain of a track or of the master (MASTER_ID) in the detail view. */
  onShowDevices: (channelId: string) => void;
}) {
  const mixer = useMixerContext();
  const tracks = project?.tracks;
  const { regular, returns } = useMemo(() => {
    const all = tracks ?? [];
    return {
      regular: all.filter((track) => track.kind !== "return"),
      returns: all.filter((track) => track.kind === "return"),
    };
  }, [tracks]);

  if (project === null) {
    return <p className="panel-hint">No project open.</p>;
  }
  return (
    <div className="mixer-view" role="region" aria-label="Mixer" data-testid="mixer-view">
      <div className="mixer-strips">
        {[...regular, ...returns].map((track) => (
          <TrackStrip
            key={track.id}
            track={track}
            returns={returns}
            mixer={mixer}
            onShowDevices={onShowDevices}
          />
        ))}
        <div className="mixer-add">
          <button
            type="button"
            onClick={onAddReturn}
            disabled={!canEdit}
            aria-keyshortcuts="Control+Alt+T"
            title="Ctrl+Alt+T"
          >
            Add return track
          </button>
        </div>
      </div>
      <MasterStrip
        master={project.master}
        returnCount={returns.length}
        mixer={mixer}
        onShowDevices={onShowDevices}
      />
    </div>
  );
}
