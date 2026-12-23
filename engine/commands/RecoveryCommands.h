#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers settings.get, settings.set, recovery.list, recovery.restore and recovery.discard (T-086,
    vibe/recovery/Autosave.h). */
void registerRecoveryCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
