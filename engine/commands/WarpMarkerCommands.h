#pragma once

#include "vibe/model/WarpMarkers.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace vibe::commands
{
class CommandDispatcher;

/** T-134: clip.setWarpMarkers, clip.removeWarpMarkers, clip.getWarpMarkers. */
void registerWarpMarkerCommands (CommandDispatcher& dispatcher);

/** Gives a clip with warp markers, before or after the change, another warp: checks that the clip can keep its place
    (errors at `path`), then changes it as one undo step. While the clip stays warped, its offset, loop and length keep
    their beats, but a clip that played to the end of its file still does. When it is switched off (no `sourceBpm`) it
    keeps the part of the file it plays. */
void changeMarkedWarp (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm,
                       const std::vector<model::WarpMarker>& markers, const std::string& path);
} // namespace vibe::commands
