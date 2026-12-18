#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of project.* and edit.* commands (project.new, project.get, edit.undo, edit.redo). */
void registerCoreCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
