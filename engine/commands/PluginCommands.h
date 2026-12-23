#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the plugin catalogue commands (plugins.scan, plugins.list; T-039). See
    schema/commands/plugins.*.json. */
void registerPluginCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
