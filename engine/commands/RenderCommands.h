#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers project.render (offline render of the master to a WAV file, T-089) and export.audio (T-083). */
void registerRenderCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
