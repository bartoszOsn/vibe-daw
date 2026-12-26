#pragma once

#include "vibe/model/LiveChanges.h"

#include <tracktion_engine/tracktion_engine.h>

namespace vibe::audio
{
class TrackFaderPlugin;
}

namespace vibe::model
{
/**
    Track mixer state (T-047): fader (volume, pan), mute and solo.

    Volume and pan live in the track's fader, a vibe::audio::TrackFaderPlugin that is the last plugin of the
    track's plugin list. track.create adds it to every new track (insertTrack()); a track without one (a project
    saved before T-047, or a foreign Edit) behaves as 0 dB / centre and gets its fader on the first mixer.setVolume
    or mixer.setPan. Devices inserted later must go before the fader (post-fader chain = fader last).

    Mute and solo are Tracktion's track properties (IDs::mute / IDs::solo), which Tracktion sets without undo;
    setTrackMuted() / setTrackSoloed() write them through the Edit's UndoManager instead. Tracktion's renderer
    and live playback honour both. The solo of a layer (T-138, Layers.h) is a property of ours, because it is local to
    its rack.

    Mutating functions record their changes in the Edit's UndoManager and do not validate their arguments
    (command handlers do); setting the current value records nothing. Message thread only.
*/

/** The fader of a plugin list (a track's, or the master plugin list, which holds the master's pan fader, see
    Master.h), or nullptr if it has none yet. */
[[nodiscard]] audio::TrackFaderPlugin* findFader (tracktion::PluginList& plugins);
[[nodiscard]] audio::TrackFaderPlugin* findFader (tracktion::Track& track);

/** The list's fader, appended to the end of the list first if it has none (recorded in the Edit's UndoManager).
    Throws std::runtime_error if Tracktion cannot insert it. */
audio::TrackFaderPlugin& ensureFader (tracktion::PluginList& plugins);
audio::TrackFaderPlugin& ensureFader (tracktion::Track& track);

/** Fader volume in dB (-100 = -inf) and pan (-1..1); 0 / 0 for a track without a fader. */
[[nodiscard]] float trackVolumeDb (tracktion::Track& track);
[[nodiscard]] float trackPan (tracktion::Track& track);

/** A volume in dB or a pan as the API reports it: rounded to 4 decimals, not float noise. */
[[nodiscard]] double reportedMixerValue (float value);

void setTrackVolumeDb (tracktion::Track& track, float volumeDb, ChangeMode mode = ChangeMode::undoable);
void setTrackPan (tracktion::Track& track, float pan, ChangeMode mode = ChangeMode::undoable);

/** T-101: where the volume / pan of a fader (ensureFader) is stored, for gestures (LiveChanges.h). */
[[nodiscard]] StoredValue faderVolumeValue (audio::TrackFaderPlugin& fader);
[[nodiscard]] StoredValue faderPanValue (audio::TrackFaderPlugin& fader);

[[nodiscard]] bool isTrackMuted (const tracktion::Track& track);
[[nodiscard]] bool isTrackSoloed (const tracktion::Track& track);
void setTrackMuted (tracktion::Track& track, bool muted);
void setTrackSoloed (tracktion::Track& track, bool soloed);
} // namespace vibe::model
