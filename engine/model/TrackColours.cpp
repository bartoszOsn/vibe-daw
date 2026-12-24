#include "vibe/model/TrackColours.h"

#include "vibe/model/Clips.h"

namespace vibe::model
{
std::optional<std::string> trackColourString (const tracktion::Track& track)
{
    const auto colour = track.getColour();
    if (colour.isTransparent()) // Tracktion's default: no colour
        return std::nullopt;
    return ("#" + colour.toDisplayString (false)).toStdString();
}

void setTrackColour (tracktion::Track& track, juce::Colour colour)
{
    if (track.getColour() != colour)
        track.setColour (colour);
}

void useTrackColour (tracktion::Clip& clip)
{
    if (const auto* track = trackOf (clip); track != nullptr && !track->getColour().isTransparent())
        clip.setColour (track->getColour());
}
} // namespace vibe::model
