#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the sample folder commands (samples.*, T-148). See schema/commands/samples.*.json. */
void registerSampleCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
