#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the key of the song (T-129): key.set, key.move and key.remove. See schema/commands/ and
    vibe/model/KeyChanges.h for their semantics. */
void registerKeyCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
