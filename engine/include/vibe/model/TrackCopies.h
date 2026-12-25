#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <vector>

namespace vibe::model
{
/** `tracks` in display order without repeats and without those inside a listed group (the group brings them along). */
[[nodiscard]] std::vector<tracktion::Track*> outermostTracks (tracktion::Edit& edit,
                                                              const std::vector<tracktion::Track*>& tracks);

/** `tracks` and everything in the groups among them, in display order. */
[[nodiscard]] std::vector<tracktion::Track*> withGroupContents (tracktion::Edit& edit,
                                                                const std::vector<tracktion::Track*>& tracks);

/**
    T-124: copies `tracks` (the result of outermostTracks()), groups with everything in them. The copies of the tracks
    that are in the same group (or in none) come together, in display order, directly behind the last of them.

    A copy is the track's whole state with new ids for tracks, clips and devices, so it holds everything the project
    saves for the track: clips and notes, devices (hosted plugins with their state as it is now), sampler sounds,
    sends, automation, fader, mute, solo, name, colour, input and monitoring. It is not armed. Its sends feed the same
    return tracks; the copy of a return track gets a bus of its own, which nothing feeds yet. A device with a sidechain
    listens to the copy of its source if that is copied in the same call, else to the same source (T-136).

    Returns the copies of `tracks`, without the contents of groups. The caller checks the track limit. Records its
    changes in the Edit's UndoManager. Throws std::runtime_error if Tracktion refuses a track. Message thread only.
*/
std::vector<tracktion::Track*> duplicateTracks (tracktion::Edit& edit, const std::vector<tracktion::Track*>& tracks);
} // namespace vibe::model
