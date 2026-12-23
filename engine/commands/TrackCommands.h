#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the track.* commands (track.create, track.delete, track.rename, track.list,
    track.move). See schema/commands/track.*.json for their semantics. */
void registerTrackCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
