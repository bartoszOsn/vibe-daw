#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the app.* commands (app.getMcpInfo, T-099). See schema/commands/app.*.json. */
void registerAppCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
