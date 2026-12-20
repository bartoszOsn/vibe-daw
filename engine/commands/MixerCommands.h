#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the mixer channel commands (T-047): mixer.setVolume, mixer.setPan, track.setMute and
    track.setSolo; mixer.getMeters (T-050). See schema/commands/ and vibe/model/Mixer.h for their semantics. */
void registerMixerCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
