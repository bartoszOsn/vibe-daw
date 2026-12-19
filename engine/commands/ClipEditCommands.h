#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the clip editing commands (clip.duplicate, clip.split, clip.update; T-020;
    clip.setStart; T-028). See
    schema/commands/clip.*.json. */
void registerClipEditCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
