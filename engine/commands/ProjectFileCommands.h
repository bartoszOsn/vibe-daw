#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers project.save and project.open (project folders, see vibe/model/ProjectFile.h). */
void registerProjectFileCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
