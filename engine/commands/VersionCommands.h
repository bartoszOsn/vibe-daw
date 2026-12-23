#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers version.save, version.list and version.switch (T-079, vibe/versioning/ProjectVersions.h). */
void registerVersionCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
