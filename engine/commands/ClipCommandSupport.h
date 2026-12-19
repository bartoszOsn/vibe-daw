#pragma once

#include "vibe/commands/CommandResult.h"
#include "vibe/model/Clips.h"

#include <string>

namespace vibe::commands::clip_support
{
/** Validation helpers shared by the clip command handlers (ClipCommands.cpp, ClipEditCommands.cpp). Each throws
    a CommandFailure with the documented error code. */

juce::String toJuceString (const std::string& text);

/** invalid_params with data.path = `path` and message "<path>: <reason>". */
CommandFailure invalidParam (const std::string& path, const std::string& reason);

/** The track with this id; it must be a MIDI track (`path` names the parameter for the error). */
tracktion::AudioTrack& requireMidiTrack (tracktion::Edit& edit, const std::string& trackId, const std::string& path);

/** The MIDI clip with this id, or clip_not_found. */
tracktion::MidiClip& requireClip (tracktion::Edit& edit, const std::string& clipId);

/** The arrangement track holding `clip` (internal_error if it has none). */
tracktion::AudioTrack& requireTrackOf (tracktion::Clip& clip);

/** invalid_params unless value > 0. */
void requirePositive (double value, const std::string& path);

/** Checks that `span` fits the Edit (invalid_params at `lengthPath`) and does not overlap another clip on
    `track` than `ignore` (clip_overlap). */
void requireFreeSpan (tracktion::AudioTrack& track, const model::BeatSpan& span, const tracktion::Clip* ignore,
                      const std::string& lengthPath);

/** limit_exceeded if `track` already holds the maximum number of clips. */
void requireRoomForClip (tracktion::AudioTrack& track);
} // namespace vibe::commands::clip_support
