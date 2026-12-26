#pragma once

#include "vibe/commands/CommandResult.h"

#include <tracktion_engine/tracktion_engine.h>

#include <string>

namespace vibe::commands::channel_support
{
/** Lookups of the id parameters of commands (T-138, ADR T-137-3). A layer of an instrument (vibe/model/Layers.h) is a
    channel but no track: its id is accepted only by commands that act on a channel. */

/** For an id that model::findTrack() does not find: track_not_found, or for a layer invalid_params (data.path = `path`)
    with the track that owns it. */
[[nodiscard]] CommandFailure noSuchTrack (tracktion::Edit& edit, const std::string& id,
                                          const std::string& path = "params.trackId");

/** The track, return track or group; noSuchTrack() otherwise. */
[[nodiscard]] tracktion::Track& requireTrack (tracktion::Edit& edit, const std::string& id,
                                              const std::string& path = "params.trackId");

/** The track, return track, group or layer; track_not_found otherwise. */
[[nodiscard]] tracktion::Track& requireChannel (tracktion::Edit& edit, const std::string& id);
} // namespace vibe::commands::channel_support
