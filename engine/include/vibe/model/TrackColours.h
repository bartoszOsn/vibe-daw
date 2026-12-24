#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>

namespace vibe::model
{
/**
    The colour of a track or group (T-124), Tracktion's track property IDs::colour. A track without one (every track
    before track.setColor is called for it, also in older projects) has no colour of its own: clients show a default
    and new clips get a hue by track position, as before T-124. Changing the colour leaves the clips on the track as
    they are. Changes are recorded in the Edit's UndoManager. Message thread only.
*/

/** "#RRGGBB" (uppercase hex), or nullopt if the track has no colour of its own. */
[[nodiscard]] std::optional<std::string> trackColourString (const tracktion::Track& track);

/** Setting the current colour records nothing. */
void setTrackColour (tracktion::Track& track, juce::Colour colour);

/** Gives a clip that was just made on a track the track's colour, if it has one of its own. */
void useTrackColour (tracktion::Clip& clip);
} // namespace vibe::model
