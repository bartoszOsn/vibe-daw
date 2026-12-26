#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handler of clip.join (T-121, docs/decisions/T-121.md). */
void registerClipJoinCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
